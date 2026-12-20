import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import ForeverTAS.Viewer 1.0

// The field owns one request at a time. Text changes and suggestions are
// inert; only submitting the complete line can change the view. Saving or
// starting/stopping work needs a separate review gesture, never auto-repeat.
Popup {
    id: panel
    objectName: "localCommandPalette"
    required property var backend
    required property var session
    required property var history
    required property var summaryText
    // A review describes a particular tab/TAS/file. Do not relabel an old
    // card with the new context while waiting for the next keypress.
    // The map key/name can arrive later when the *same* file finishes loading.
    readonly property var commandTas: session?.tas ?? null
    readonly property string commandFile: commandTas?.scenarioPath ?? ""
    property bool applying: false
    function retireContext() {
        if (visible && !applying)
            close()
    }
    onSessionChanged: retireContext()
    onCommandTasChanged: retireContext()
    onCommandFileChanged: retireContext()
    property bool expandedResult: false
    property var imported: null
    property alias cueMode: appearance.cueMode
    property string configuredVoiceVersion: ""
    property var guideHandoff: null
    signal presentTypedGuide(var handoff)
    signal typedWarm(string ticket, bool waiting)
    property var warming: null
    function finishTyped(value,entered,log) {
        if (value.status==="prepared") {
            guideHandoff={value:value,text:entered,version:log?Preferences.feedbackModuleVersion():"",log:log}
            close()
            return
        }
        if (log && Preferences.voiceFeedbackEnabled) Preferences.recordVoiceFeedback("typed","typed",Preferences.feedbackModuleVersion(),
            entered,value.command || "",value.status,value.message || value.brief || summaryText(value),configuredVoiceVersion)
        publish(value,field)
    }
    Connections {
        target: panel.backend
        function onStartupCommandFinished(id,value){
            const w=panel.warming
            if(!w || w.ticket!==id)return
            panel.warming=null;panel.typedWarm(id,false)
            if(!panel.visible)return
            panel.applying=true
            try{panel.finishTyped(value,w.text,w.log)}finally{panel.applying=false}
        }
    }
    signal cue(var outcome, Item origin)
    signal dismissCue()
    Settings {
        id: appearance
        category: "LocalControl"
        property int cueMode: 0
    }
    function publish(outcome, origin) {
        expandedResult = false
        result = outcome
        cue(outcome, origin)
    }
    function undoPassEdit() {
        if (!backend || !backend.canUndoPassEdit || reviewing)
            return
        ticket = ""
        publish(backend.submit(backend.begin(), "undo last pass edit"), undoPass)
        field.forceActiveFocus()
        field.selectAll()
    }
    property string ticket: ""
    property var result: ({})
    property int selected: -1
    readonly property bool reviewing: result.status === "review"
    readonly property var matches: backend && visible && !reviewing
                                   ? backend.suggest(field.text) : []
    width: Math.min(524, Math.max(220, parent.width - 24))
    x: Math.round((parent.width - width) / 2)
    y: Math.round(parent.height * 0.12)
    padding: 14
    focus: true
    modal: true
    dim: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    background: GlassPopupBackground {}

    function renew() {
        dismissCue()
        result = ({})
        expandedResult = false
        selected = -1
        ticket = backend ? backend.begin() : ""
    }
    function choose(index) {
        if (index < 0 || index >= matches.length)
            return
        field.text = matches[index]
        renew()
        field.forceActiveFocus()
        field.cursorPosition = field.text.length
    }
    function send() {
        if (selected >= 0) {
            choose(selected)
            return
        }
        if (!backend || reviewing || !ticket.length || !field.text.trim().length)
            return
        const current = ticket
        ticket = ""
        applying = true
        const entered = field.text
        const log = Preferences.voiceFeedbackEnabled
        if (log) Preferences.beginVoiceFeedback()
        try {
            const value=cueMode===0 && backend.submitPresented ? backend.submitPresented(current, entered) : backend.submit(current,entered)
            if(value.status==="warming"){
                warming={ticket:current,text:entered,log:log}
                typedWarm(current,true)
                return
            }
            finishTyped(value,entered,log)
            if(guideHandoff)return
        }
        finally { applying = false }
        if (!reviewing) {
            field.forceActiveFocus()
            field.selectAll()
        }
    }
    function applyReview() {
        if (!backend || !reviewing)
            return
        applying = true
        try { publish(backend.confirm(result.ticket), field) }
        finally { applying = false }
        field.forceActiveFocus()
        field.selectAll()
    }
    function inspectVoice(outcome, spoken, retainedTicket) {
        imported = {outcome, spoken, retainedTicket}
        open()
    }
    onOpened: {
        backend.bindHistory(history)
        if (imported) {
            const previous = imported
            imported = null
            field.text = previous.spoken
            selected = -1
            result = previous.outcome
            expandedResult = true
            ticket = previous.retainedTicket || backend.begin()
        } else {
            field.clear()
            renew()
        }
        field.forceActiveFocus()
        field.selectAll()
    }
    onAboutToHide: {
        if (guideHandoff) return
        if (reviewing)
            cue({status: "cancelled", message: qsTr("Pending command discarded.")}, field)
        else
            dismissCue()
        if (backend)
            backend.cancel()
    }
    onClosed: {
        const handoff=guideHandoff
        guideHandoff=null
        if (!handoff && backend) backend.cancel()
        if (handoff) Qt.callLater(() => panel.presentTypedGuide(handoff))
        ticket = ""
        result = ({})
        expandedResult = false
        imported = null
        field.clear()
    }

    contentItem: ColumnLayout {
        spacing: 9
        RowLayout {
            Layout.fillWidth: true
            Label {
                text: qsTr("Local commands")
                font.bold: true
                color: AppTheme.text
            }
            Label {
                Layout.fillWidth: true
                text: panel.session ? panel.session.name : ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignRight
                color: AppTheme.textMuted
            }
        }
        ThemedTextField {
            id: field
            objectName: "localCommandField"
            Accessible.name: qsTr("ForeverTAS command")
            Layout.fillWidth: true
            selectByMouse: true
            placeholderText: qsTr("Try “go to the next checkpoint” or “search status”")
            color: AppTheme.text
            placeholderTextColor: AppTheme.textMuted
            selectionColor: AppTheme.selection
            selectedTextColor: AppTheme.text
            font.pixelSize: 13
            leftPadding: 10
            rightPadding: 10
            implicitHeight: 32
            background: Rectangle {
                radius: AppTheme.controlRadius
                color: AppTheme.field
                border.color: field.activeFocus ? AppTheme.focus : AppTheme.fieldBorder
            }
            onTextEdited: {
                panel.selected = -1
                if (!panel.ticket.length || panel.reviewing || panel.result.message)
                    panel.renew()
            }
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    event.accepted = true
                    if (!event.isAutoRepeat && !inputMethodComposing) {
                        if (panel.reviewing && event.modifiers === Qt.ControlModifier)
                            panel.applyReview()
                        else
                            panel.send()
                    }
                } else if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
                    event.accepted = true
                    const count = panel.matches.length
                    if (count > 0) {
                        if (panel.selected < 0)
                            panel.selected = event.key === Qt.Key_Down ? 0 : count - 1
                        else
                            panel.selected = (panel.selected + (event.key === Qt.Key_Down ? 1 : -1) + count) % count
                    }
                }
            }
        }
        Label {
            objectName: "localCommandResponse"
            Layout.fillWidth: true
            visible: text.length > 0
            text: panel.expandedResult || panel.reviewing || (panel.result.status !== "ok" && panel.result.status !== "accepted")
                  ? (panel.result.message ?? "") : panel.summaryText(panel.result)
            textFormat: Text.PlainText
            color: panel.reviewing || panel.result.status === "proposal" || panel.result.status === "ok" || panel.result.status === "accepted"
                   ? AppTheme.text : AppTheme.error
            wrapMode: Text.Wrap
            maximumLineCount: panel.reviewing ? 40 : 10
            elide: Text.ElideRight
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: !panel.reviewing && !panel.result.message
            spacing: 1
            Repeater {
                model: panel.matches
                delegate: ThemedItemDelegate {
                    required property int index
                    required property string modelData
                    Layout.fillWidth: true
                    text: modelData
                    implicitHeight: 27
                    highlighted: index === panel.selected
                    onClicked: panel.choose(index)
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: panel.reviewing ? qsTr("Edit to revise · Esc to cancel")
                      : qsTr("↑ ↓ Choose an example · Enter to run · Esc to close")
                color: AppTheme.textMuted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            ThemedButton {
                id: undoPass
                objectName: "localPassUndo"
                visible: !!panel.backend && panel.backend.canUndoPassEdit && !panel.reviewing
                text: qsTr("Undo passes")
                onClicked: panel.undoPassEdit()
            }
            ThemedButton {
                objectName: "localTrailMode"
                flat: true
                text: panel.cueMode === 0 ? qsTr("Guided cursor") : panel.cueMode === 1 ? qsTr("Still highlights") : qsTr("Cues off")
                Accessible.name: qsTr("Action feedback: ") + text
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Cycle guided cursor, reduced motion and off")
                onClicked: panel.cueMode = (panel.cueMode + 1) % 3
            }
            ThemedButton {
                objectName: "localCommandDetails"
                visible: !panel.reviewing && !!panel.result.message && panel.summaryText(panel.result) !== panel.result.message
                text: panel.expandedResult ? qsTr("Less") : qsTr("Details")
                onClicked: panel.expandedResult = !panel.expandedResult
            }
            ThemedButton {
                objectName: "localCommandManual"
                visible: !!panel.result.data?.place
                text: qsTr("Open manual")
                onClicked: {
                    const place = panel.result.data.place
                    panel.close()
                    Manual.open(place)
                }
            }
            ThemedButton {
                objectName: "localCommandApply"
                visible: panel.reviewing
                highlighted: true
                text: qsTr("Apply  Ctrl+Enter")
                onClicked: panel.applyReview()
            }
        }
    }
}
