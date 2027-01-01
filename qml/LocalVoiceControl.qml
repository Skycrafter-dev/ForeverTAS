import QtQuick
import QtQuick.Controls
import QtCore
import ForeverTAS.Viewer 1.0

// The mic lives in the tab strip. Voice, typed commands and sensitive review
// share the native backend. Continuous input is an explicit foreground choice.
Item {
    id: bar
    objectName: "localVoiceControl"
    required property var voice
    required property var backend
    required property var session
    required property var history
    required property bool available
    property int cueMode: 0
    signal cue(var outcome, Item source)
    signal earlyCue(var outcome, Item source)
    signal dismissCue()
    signal inspect(var outcome, string transcript, string ticket)
    readonly property bool inFlight: voice && (voice.listening || voice.finishing) || prepared.length > 0
                                     || !!backend?.historyCopyPending || !!backend?.firstRunPending
                                     || !!backend?.openedReplayLoading || heldSpeech!==null
    readonly property bool pendingReview: outcome.status === "review"
    readonly property bool canCancel: inFlight || pendingReview || choosingAlternative || outcome.status === "clarify"
    property var alternateOffer: ({})
    property string alternateReply: ""
    property string alternateHint: ""
    readonly property bool choosingAlternative: !!alternateOffer.offer
    property string ticket: ""
    property string prepared: ""
    property string transcript: ""
    property var outcome: ({})
    Settings {
        id: inputPreferences
        category: "LocalVoiceInput"
        property bool configured: false
        property bool always: false
        property bool toggle: false
        property int pauseMs: 1000
        property string device: ""
    }
    property alias alwaysListening: inputPreferences.always
    property alias toggleGesture: inputPreferences.toggle
    property alias pauseMs: inputPreferences.pauseMs
    property alias deviceName: inputPreferences.device
    property bool armed: false
    property bool muted: true
    property bool restoreAfterHold: false
    property bool deviceError: false
    property var heldSpeech: null
    property string warmTicket: ""
    property bool typedWarmLabel: false
    function showModuleWait(id,waiting,typed){
        if(!waiting && warmTicket!==id)return
        warmTicket=waiting?id:"";typedWarmLabel=waiting&&typed
        liveFade.stop()
        liveText=waiting?qsTr("Getting voice ready…"):"";transcriptShown=waiting
    }
    function finishSpoken(value,heard,automatic){
        if(value.text)heard=value.text
        if(value.status==="disagree"){
            backend.cancel();transcript=heard
            if(voice?.reportOutcome)voice.reportOutcome("","refused",value.message || "Readings disagree")
            publish({status:"clarify",message:value.message || qsTr("The readings disagree. Nothing ran.")},false)
            return
        }
        if(value.status==="choices"){presentAlternatives(value);return}
        if(voice?.reportOutcome)voice.reportOutcome(value.command||"",value.status||"",value.message||"")
        transcript=heard
        if(value.status==="prepared")prepared=value.ticket
        else dismissCue()
        if(value.status==="proposal")backend.cancel()
        publish(value,automatic&&cueMode===0)
    }
    Connections {
        target:bar.backend
        function onStartupCommandFinished(id,value){
            const w=bar.heldSpeech
            if(!w||w.ticket!==id)return
            bar.heldSpeech=null;bar.showModuleWait(id,false,false)
            bar.finishSpoken(value,w.heard,w.automatic)
        }
    }
    property string liveText: ""
    property bool transcriptShown: false
    readonly property string displayState: !armed ? qsTr("Off") : alwaysListening && muted ? qsTr("Muted") : voice?.finishing ? qsTr("Thinking")
        : prepared.length ? qsTr("Applying") : voice?.capturing || voice?.listening ? qsTr("Listening")
        : voice?.preparing ? qsTr("Loading") : alwaysListening ? qsTr("Muted") : qsTr("Ready")
    signal configurePreferences()
    function reconcile() {
        if (!loaded || !voice || !alwaysListening || !armed || !available || muted || deviceError) return
        if(options.visible || modelDownload.visible || choosingAlternative || pendingReview || prepared.length ||
           backend?.historyCopyPending || backend?.firstRunPending || backend?.openedReplayLoading) {
            // No stale, ambient follow-up should execute after a review or a context switch.
            if(voice.monitoring && !voice.listening && !voice.finishing) voice.discardMonitorTail()
            return
        }
        if(!voice.listening && !voice.finishing && !voice.preparing && voice.ready) voice.monitor()
    }
    function scheduleMonitor() { Qt.callLater(bar.reconcile) }
    onCanCancelChanged: scheduleMonitor()
    onMutedChanged: scheduleMonitor()
    onAlwaysListeningChanged: {
        if (!loaded) return
        muted = true
        restoreAfterHold = false
        if (voice?.capturing || voice?.listening || voice?.finishing) voice.cancel()
    }
    onPauseMsChanged: if (loaded && voice?.setPauseMs) voice.setPauseMs(pauseMs)
    onDeviceNameChanged: if (loaded && voice?.selectInput) {
        deviceError = false; voice.selectInput(deviceName); scheduleMonitor()
    }
    function setMuted(value) {
        muted=value
        if (value) {
            if (voice?.capturing || voice?.listening || voice?.finishing) cancel()
        } else {
            deviceError=false
            if (voice && !voice.ready && !voice.preparing) voice.prepare()
            scheduleMonitor()
        }
    }
    function switchMode(always) {
        alwaysListening=always
        activateInput(always)
    }
    function activateInput(listenNow) {
        if (!voice) return
        armed=true; inputPreferences.configured=true; deviceError=false
        muted=!listenNow; options.close()
        if (!voice.ready) voice.prepare()
        scheduleMonitor()
    }
    function listenButton() {
        if (!available || !voice) return
        if (!armed) { openOptions(); return }
        if (alwaysListening) { setMuted(!muted); return }
        if (voice?.listening) releaseTalk(); else startTalk()
    }
    // the saved choice (Preferences > Voice, or this mic's options): typed commands follow it too
    readonly property bool runOnRelease: Preferences.voiceRunClearCommands
    property bool executeThisUtterance: false
    property bool loaded: false
    property bool presented: false
    property bool completing: false
    readonly property string reply: concise(outcome)
    readonly property bool showReply: presented && reply.length > 0 && !voice?.listening
    readonly property bool showUndo: showReply && outcome.status === "ok" && outcome.data?.changed > 0
                                    && outcome.command !== "passes.undo" && !!backend && backend.canUndoPassEdit
    implicitWidth: content.implicitWidth + 4
    implicitHeight: 24
    visible: !!voice
    onAvailableChanged: {
        if (!loaded) return
        if (!available) { restoreAfterHold=false; deactivate() }
        else scheduleMonitor()
    }
    readonly property var commandTas: session?.tas ?? null
    readonly property string commandFile: commandTas?.scenarioPath ?? ""
    function retireFileContext() {
        // A map can be replaced without replacing its tab. Keep asynchronous
        // navigation by a command that has already been accepted intact.
        if (loaded && !completing && (pendingReview || choosingAlternative || ticket.length || prepared.length || heldSpeech!==null))
            deactivate()
    }
    onCommandTasChanged: retireFileContext()
    onCommandFileChanged: retireFileContext()
    onSessionChanged: if (loaded && !completing) deactivate()
    Component.onCompleted: {
        loaded=true; armed=inputPreferences.configured
        if (voice?.selectInput) voice.selectInput(deviceName)
        if (voice?.setPauseMs) voice.setPauseMs(pauseMs)
        // Restoring an always-listening profile starts visibly muted.
        // Never open a device on process startup without a fresh gesture.
    }

    function concise(value) {
        const s = value.status, data = value.data || {}, action = value.command
        if (!s || s === "prepared") return ""
        if (value.brief) return value.brief
        if (s === "proposal") return value.preview ? qsTr("Transcript ready") : qsTr("Not run")
        if (s === "review") {
            if (action === "search.start") return data.devices?.length === 1 && data.devices[0] === "cpu"
                                                 ? qsTr("Start CPU search?") : qsTr("Start local search?")
            if (action === "search.stop") return qsTr("Stop the search?")
            if (action === "search.horizon") return qsTr("Search end → %1 s?").arg(Number(data.horizon_ms)/1000)
            if (action === "tas.add_input") return qsTr("Add %1?").arg(data.input || qsTr("input"))
            return qsTr("Review change")
        }
        if (s === "cancelled") return qsTr("Cancelled")
        if (s === "stale") return qsTr("Target changed")
        if (s === "watch") return value.brief || ""
        if (s === "invalid") return qsTr("No clear command")
        if (s !== "ok" && s !== "accepted") {
            const reason = String(value.message || "").split(/\n|\.\s/)[0].trim()
            return reason.length && reason.length <= 78 ? reason : qsTr("Not applied")
        }
        if (data.passes) {
            const n = data.changed
            const channel = data.channel || ""
            const label = n === 1 ? qsTr("pass") : qsTr("passes")
            if (action === "passes.list")
                return data.access === "writes" ? qsTr("%1 %2 writers").arg(data.matched).arg(channel)
                                                : qsTr("%1 %2 readers").arg(data.matched).arg(channel)
            if (!n) return data.matched ? qsTr("Already set") : qsTr("No matching passes")
            if (action === "passes.disable") return qsTr("Disabled %1 %2 %3").arg(n).arg(channel).arg(label)
            if (action === "passes.enable") return qsTr("Enabled %1 %2 %3").arg(n).arg(channel).arg(label)
            return qsTr("Restored %1 %2").arg(n).arg(label)
        }
        if (action === "search.status")
            return data.state === "searching" ? qsTr("%L1 attempts · running").arg(Number(data.attempts) || 0)
                                              : qsTr("%L1 attempts · %2").arg(Number(data.attempts) || 0).arg(data.state || qsTr("idle"))
        if (action === "viewer.clock" || action === "viewer.seek")
            return qsTr("%1 s").arg((Number(data.time_ms) / 1000).toFixed(3))
        if (action === "viewer.step") return qsTr("Tick %1").arg(data.tick)
        if (action === "viewer.play") return qsTr("Playing")
        if (action === "viewer.pause") return qsTr("Paused")
        if (action === "tas.inputs") return data.valid ? qsTr("Base r%1 · valid").arg(data.revision) : qsTr("Input script has errors")
        if (action === "app.help") return qsTr("Try “pause”, “search status”, or “list passes that modify brake inputs”.")
        if (action === "app.explain")
            return String(data.summary || data.snippet || data.title || value.message || "").replace(/\s+/g, " ").trim().slice(0, 160)
        if (action === "app.status") return qsTr("%1 · %2").arg(data.map || qsTr("No map")).arg(data.search || qsTr("idle"))
        if (action === "tabs.list") return qsTr("%1 tabs").arg(data.count)
        const message = String(value.message || "").split("\n")[0]
        return message.length <= 31 ? message : s === "ok" ? qsTr("Done") : qsTr("Requested")
    }

    function focusMic() { mic.forceActiveFocus(Qt.ShortcutFocusReason) }
    function openOptions() {
        if (available && voice && !inFlight && !pendingReview)
            options.open()
    }
    function setSpeechEngine(value) {
        const install = voice?.modelInstaller
        if (!install || value === install.engine || install.busy || voice.preparing ||
                voice.finishing || voice.listening || inFlight || pendingReview) return
        if (voice.monitoring) voice.cancel()
        if (voice.capturing || !install.chooseEngine(value)) return
        voice.invalidateModel()
        if (armed) voice.prepare()
    }
    function chooseSpeechModel() {
        if(!voice?.modelInstaller || canCancel || voice.capturing || voice.listening || voice.finishing)return
        if(voice.monitoring)voice.cancel()
        voice.modelInstaller.selectPreferred()
        modelDownload.open()
    }
    function chooseMode(execute) {
        if (!available || !voice || inFlight || pendingReview)
            return
        scanToIdle()
        Preferences.voiceRunClearCommands = execute
        activateInput(alwaysListening)
        focusMic()
    }
    function scanToIdle() {
        outcome = ({})
        transcript = ""
        presented = false
        receiptTimer.stop()
    }
    function deactivate() {
        // Focus/dialog/tab transitions invalidate pending work, including
        // handoff. They do not silently arm or open the microphone later.
        if (!completing && feedbackInput) finishFeedback({status:"cancelled",message:qsTr("Command cancelled before completion.")})
        const wasActive = canCancel || ticket.length || !!voice?.capturing
        liveFade.stop(); transcriptShown=false; liveText=""
        alternateReply = ""
        alternateOffer = ({})
        choicePopup.close()
        ticket = prepared = ""
        if (wasActive && voice) voice.cancel()
        if (wasActive && backend) backend.cancel()
        if (options.visible) options.close()
        scanToIdle()
        dismissCue()
    }
    function cancel() {
        const show = canCancel || ticket.length
        const afterOpen = !!backend?.openedReplayLoading ||
                          (!!outcome.data?.opened_before_seek && (prepared.length || outcome.status === "clarify"))
        const beforePlayback = !!outcome.data?.followup_play && prepared.length
        deactivate()
        if (!show) return
        if (afterOpen) publish({status: "changed", brief: qsTr("Copy opened · Not moved"),
                                message: qsTr("The copied result remains; the checkpoint move was cancelled.")}, false)
        else if (beforePlayback) publish({status: "cancelled", brief: qsTr("Playback not started")}, false)
        else publish({status: "cancelled", message: qsTr("Not run.")}, false)
    }
    function disarm() {
        deactivate()
        armed = false; muted = true; inputPreferences.configured=false
    }

    // Only the physical button or a keyboard-focused button press starts
    // an SDL device. Choosing a mode just warms the decoder.
    function prepareAlternativeSpeech() {
        if (!available || !armed || !voice || !choosingAlternative || !choicePopup.visible || inFlight) return false
        const token = backend.beginAlternativeReply(alternateOffer.offer)
        if (!token.length) { finishAlternative({status:"stale",message:qsTr("The pending choice changed.")}); return false }
        alternateReply = token
        if (voice.setReplyVocabulary) voice.setReplyVocabulary(alternateOffer.vocabulary || [])
        alternateHint = ""
        return true
    }
    function presentAlternatives(value) {
        finishFeedback(value)
        alternateOffer=value
        alternateReply=""
        alternateHint=""
        outcome=value
        presented=false
        receiptTimer.stop()
        choicePopup.open()
        focusMic()
    }
    function finishAlternative(result) {
        alternateReply=""
        if(result.status==="unrelated"){finishFeedback(result);alternateHint=result.message || qsTr("Choose an option or cancel.");return}
        alternateOffer=({})
        alternateHint=""
        choicePopup.close()
        if (voice?.reportOutcome) voice.reportOutcome(result.command || "",result.status || "",result.message || "")
        if(result.status==="prepared") prepared=result.ticket
        publish(result,cueMode===0)
    }
    property string voiceKeyLabel: "V"
    property string commandKeyLabel: "Ctrl+E"
    function releaseTalk() { if (voice?.listening) voice.finish() }
    function releaseMic() {
        if (!armed || toggleGesture) return
        if (choosingAlternative) { releaseTalk(); return }
        if (alwaysListening) {
            if (restoreAfterHold) { restoreAfterHold=false; setMuted(false) }
        } else releaseTalk()
    }
    function pressMic() {
        if (!available || !voice) return
        if (!armed) { openOptions(); return }
        if (alwaysListening && !choosingAlternative) {
            if (toggleGesture) setMuted(!muted)
            else { restoreAfterHold=!muted; setMuted(true) }
            return
        }
        if (toggleGesture && voice.listening) { releaseTalk(); return }
        startTalk()
    }
    function startTalk() {
        if(choosingAlternative) {
            if(prepareAlternativeSpeech()) voice.pressToTalk()
            return
        }
        if (!available || !voice || inFlight || pendingReview)
            return
        if (!armed) openOptions()
        else if (!modelDownload.visible) voice.pressToTalk()
    }
    // Exactly one record per final input, never a partial. A command shown as
    // a question is logged as "asked"; a later click isn't another utterance.
    property string configuredVoiceVersion: ""
    property var feedbackInput: null
    function beginFeedback(source, engine, text) {
        feedbackInput = null
        if (!Preferences.voiceFeedbackEnabled) return
        Preferences.beginVoiceFeedback()
        feedbackInput = {source:source, engine:engine || "", text:text || "", version:"", command:""}
    }
    function finishFeedback(value) {
        const f = feedbackInput
        if (!f) return
        if (!Preferences.voiceFeedbackEnabled) { feedbackInput=null; return }
        if (!f.version) f.version = Preferences.feedbackModuleVersion()
        if (value.command) f.command = value.command
        if (value.status === "prepared" || value.status === "staged") return
        feedbackInput = null
        Preferences.recordVoiceFeedback(f.source,f.engine,f.version,f.text,f.command,value.status || "refused",
            value.message || value.brief || concise(value),configuredVoiceVersion)
    }
    Connections {
        target: Preferences
        function onVoiceFeedbackEnabledChanged() { if (!Preferences.voiceFeedbackEnabled) bar.feedbackInput=null }
    }
    function publish(value, guide) {
        finishFeedback(value)
        receiptTimer.stop()
        outcome = value
        const reviewAtTarget = guide && value.status === "review" && value.command !== "search.stop"
        const quiet = value.status === "ok" && (value.command === "viewer.play" || value.command === "viewer.pause")
        presented = value.status !== "prepared" && !reviewAtTarget && !quiet
        if (value.status !== "review" && value.status !== "prepared") {
            receiptTimer.interval = value.command === "app.explain" || value.command === "app.help" ? 5100
                                  : value.status === "clarify" ? 4200
                                  : value.status === "invalid" || value.status === "blocked" ||
                                    value.status === "busy" || value.status === "changed" || value.status === "stale" ? 3500 : 2420
            receiptTimer.restart()
        }
        if (value.status === "prepared" || reviewAtTarget)
            cue(value, mic)
    }
    function showReview(expected) {
        if (pendingReview && outcome.ticket === expected)
            presented = true
    }
    function confirmReview() {
        if (!available || !pendingReview || !presented)
            return
        const token = outcome.ticket
        completing = true
        const result = backend.confirm(token)
        completing = false
        publish(result, false)
    }
    function continueOpenedReplay(value) {
        if (!available || !armed || !runOnRelease || cueMode !== 0 || !value.ticket) {
            backend?.cancel()
            return
        }
        prepared = value.ticket
        publish(value, true)
    }
    function presentTyped(handoff) {
        const value=handoff.value
        if (handoff.log && Preferences.voiceFeedbackEnabled) {
            feedbackInput={source:"typed",engine:"typed",text:handoff.text,version:handoff.version,command:value.command || ""}
        }
        if(!available || !backend.guidedCurrent(value.ticket)) {
            finishFeedback({status:"stale",message:qsTr("The command context changed. Nothing applied.")})
            if (value.ticket && backend.guidedCurrent(value.ticket)) backend.cancel()
            return
        }
        transcript=handoff.text
        prepared=value.ticket
        publish(value,true)
    }
    function completeGuide(guidedTicket) {
        if (!available || prepared !== guidedTicket || !guidedTicket.length) {
            dropGuide(guidedTicket, qsTr("Target changed"))
            return {status: "stale", message: qsTr("Target changed. Nothing applied.")}
        }
        completing = true
        prepared = ""
        const value = backend.finishGuided(guidedTicket)
        completing = false
        publish(value, false)
        return value
    }
    function dropGuide(guidedTicket, why) {
        if (!guidedTicket.length || prepared !== guidedTicket)
            return
        const afterOpen = !!outcome.data?.opened_before_seek
        const beforePlayback = !!outcome.data?.followup_play
        prepared = ""
        backend.cancel()
        if (afterOpen)
            publish({status: "changed", brief: qsTr("Copy opened · Not moved"),
                     message: qsTr("The copied result remains; no checkpoint move was applied.")}, false)
        else if (beforePlayback)
            publish({status: "cancelled", brief: qsTr("Playback not started")}, false)
        else
            publish({status: "cancelled", brief: why || qsTr("Stopped before applying"),
                     message: qsTr("No pending settings were saved.")}, false)
    }
    function undo() {
        if (!available || !backend.canUndoPassEdit || canCancel)
            return
        const command = "undo last pass edit"
        transcript = command
        const request = backend.begin()
        const value = cueMode === 0 ? backend.stageSpeech(request, command, 1) : backend.submit(request, command)
        if (value.status === "prepared") prepared = value.ticket
        publish(value, cueMode === 0)
    }
    function interrupt(expected) {
        if (prepared === expected) {
            dropGuide(expected, qsTr("Cancelled"))
        } else if (ticket === expected && expected.length) {
            ticket = ""
            voice.cancel()
            publish({status: "cancelled"}, false)
        }
    }
    function watchReady(report) {
        if (canCancel) return
        const gain = Number((Number(report.target_kph) - Number(report.base_kph)).toFixed(2))
        publish({status: "watch",
                 brief: qsTr("Ping: +%1 km/h or %L2 attempts").arg(gain).arg(Number(report.attempts))}, false)
    }
    function ping(report) {
        const text = report.reason === "speed"
                   ? qsTr("+%1 km/h over base").arg(Number(report.candidate_kph - report.base_kph).toFixed(2))
                   : qsTr("%L1 attempts").arg(Number(report.attempts))
        // A ping is independent of utterance/plan tickets. Never discard work
        // or auto-start another draw when a background observer reports.
        if (!canCancel) publish({status: "watch", brief: text}, false)
    }
    function openDetails() {
        if (!available || !outcome.status || inFlight)
            return
        const hasReview = outcome.status === "review"
        const value = outcome
        const source = transcript
        const keep = hasReview ? value.ticket : ""
        alternateReply = ""
        alternateOffer = ({})
        choicePopup.close()
        ticket = prepared = ""
        scanToIdle()
        dismissCue()
        inspect(value, source, keep)
    }

    Connections {
        target: bar.voice
        function onStateChanged() { bar.scheduleMonitor() }
        function onPartialChanged() {
            if (bar.voice?.partial) {
                liveFade.stop(); bar.liveText=bar.voice.partial; bar.transcriptShown=true
            }
        }
        function onSmallerModelOffered() {
            if(bar.armed && bar.voice?.modelInstaller){
                if(bar.voice.modelInstaller.canChooseFallback)bar.voice.modelInstaller.offerFallback()
                modelDownload.open()
            }
        }
        function onModelRequired() {
            if(bar.armed && bar.voice.modelInstaller) modelDownload.open()
        }
        function onUtteranceStarted() {
            liveFade.stop(); bar.transcriptShown=false; bar.liveText=""
            if(bar.choosingAlternative){
                if(!bar.alternateReply.length || !choicePopup.visible)bar.voice.cancel()
                return
            }
            if (!bar.available || !bar.armed || !bar.backend) {
                bar.voice.cancel()
                return
            }
            bar.dismissCue()
            bar.scanToIdle()
            bar.backend.bindHistory(bar.history)
            bar.ticket = bar.backend.begin()
            bar.executeThisUtterance = bar.runOnRelease
        }
        function onStablePlanPrefix(text) {
            if (!bar.available || !bar.armed || !bar.executeThisUtterance || !bar.runOnRelease ||
                    !bar.ticket.length || !bar.voice.listening) return
            const value = bar.backend.previewSpeechPrefix(bar.ticket, text)
            if (value.status === "preview-reset") {
                bar.dismissCue()
                return
            }
            if (value.status !== "preview") return
            if (bar.cueMode === 0)
                bar.earlyCue(value, mic)
            else
                bar.backend.visitCheckpoint(bar.ticket)
        }
        function onProposed(text, confidence) {
            bar.liveText=text; bar.transcriptShown=!!text; liveFade.restart(); bar.scheduleMonitor()
            if(bar.choosingAlternative) {
                if(!bar.alternateReply.length||!choicePopup.visible)return
                bar.beginFeedback("spoken",bar.voice.recognizerName,text)
                const reply=bar.alternateReply;bar.alternateReply=""
                bar.finishAlternative(bar.backend.answerAlternativeFinal(bar.alternateOffer.offer, reply, text,
                    bar.voice.alternatives || [], confidence, bar.voice.nativeFinal === true, bar.cueMode === 0))
                return
            }
            if (!bar.available || !bar.armed || !bar.ticket.length)
                return
            bar.beginFeedback("spoken",bar.voice.recognizerName,text)
            const current = bar.ticket
            bar.ticket = ""
            const automatic = bar.executeThisUtterance && bar.runOnRelease
            bar.executeThisUtterance = false
            const alternatives = bar.voice?.alternatives || []
            const disagreed = function(message) {
                bar.backend.cancel()
                bar.transcript = text
                if (bar.voice.reportOutcome) bar.voice.reportOutcome("", "refused", message || "Readings disagree")
                bar.publish({status:"clarify",message:message || qsTr("The readings disagree. Nothing ran.")},false)
            }
            let value
            if (automatic) {
                // The voice module decides the whole spoken final from its readings: run, card,
                // proposal, or why not. The app does what the answer says.
                value = bar.backend.speakFinal(current, text, alternatives, confidence, bar.voice.nativeFinal===true,
                                               bar.voice.stableNativeFinal===true, bar.cueMode===0)
                if(value.status==="warming"){
                    bar.heldSpeech={ticket:current,heard:text,automatic:automatic}
                    bar.showModuleWait(current,true,false)
                    return
                }
            } else {
                // Check before submitting: the readings may still settle the text or offer a card; nothing runs.
                if (alternatives.length) {
                    const rank = bar.backend.offerSpeechAlternatives(current, alternatives, text, false)
                    if (rank.status==="choices"){bar.presentAlternatives(rank);return}
                    if (rank.status === "disagree") { disagreed(rank.message); return }
                    if (rank.status === "ok") text = rank.text
                }
                value = {status: "proposal", preview: true, message: qsTr("Check what I heard before submitting.")}
            }
            bar.finishSpoken(value,text,automatic)
        }
        function onFailed(message) {
            if (bar.alwaysListening && (!bar.voice?.ready || /microphone|device|permission|audio|two minute/i.test(message || ""))) {
                bar.deviceError=true; bar.muted=true
            }
            liveFade.restart()
            bar.scheduleMonitor()
            if(bar.choosingAlternative){bar.alternateReply="";bar.alternateHint=qsTr("Try again or choose below.");return}
            // The native capture owns failure diagnostics; do not record the same utterance twice.
            if (!bar.available)
                return
            bar.dismissCue()
            if (bar.ticket.length) { bar.beginFeedback("spoken",bar.voice?.recognizerName,""); bar.backend.cancel() }
            bar.ticket = ""
            bar.publish({status: "invalid", message: message}, false)
        }
    }

    Timer { id: liveFade; interval: 1700; onTriggered: bar.transcriptShown=false }
    // A compact, click-through single line near the control, not a banner.
    Label {
        parent: Overlay.overlay
        z: 8
        objectName: "voiceLiveTranscript"
        opacity: bar.transcriptShown ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: bar.cueMode === 0 ? 160 : 0 } }
        visible: opacity > 0.01 && !!bar.liveText && (bar.available || bar.typedWarmLabel) && !bar.pendingReview && !bar.choosingAlternative
        readonly property point anchor: bar.mapToItem(parent, bar.width, bar.height + 5)
        x: Math.max(4,anchor.x-width); y: anchor.y
        width: Math.min(implicitWidth,340); leftPadding: 6; rightPadding: 6
        text: bar.liveText; textFormat: Text.PlainText
        elide: Text.ElideLeft; font.pixelSize: 12; color: AppTheme.text
        background: Rectangle { radius: 4; color: AppTheme.panel }
    }
    Timer {
        id: receiptTimer
        interval: 1950
        onTriggered: bar.presented = false
    }
    Shortcut {
        sequence: "Escape"
        context: Qt.WindowShortcut
        enabled: bar.available && bar.canCancel && !options.visible
        onActivated: bar.cancel()
    }
    Shortcut {
        sequence: "Ctrl+Return"
        context: Qt.WindowShortcut
        enabled: bar.available && bar.pendingReview && bar.presented
        onActivated: bar.confirmReview()
    }

    Row {
        id: content
        height: parent.height
        anchors.right: parent.right
        anchors.rightMargin: 2
        spacing: 4

        ThemedIconButton {
            id: cancelButton
            objectName: "localVoiceCancel"

            visible: bar.canCancel
            width: visible ? 23 : 0
            height: 23
            padding: 5
            anchors.verticalCenter: parent.verticalCenter
            icon.source: "qrc:/icons/x.svg"
            icon.color: hovered ? AppTheme.text : AppTheme.textMuted
            icon.width: 12
            icon.height: 12
            Accessible.name: qsTr("Cancel voice command")
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Cancel (Esc)")
            background: Rectangle {
                radius: 5 * AppTheme.cornerScale; color: parent.hovered || parent.activeFocus ? AppTheme.surfaceRaised : "transparent"
            }
            onClicked: bar.cancel()
        }
        ThemedToolButton {
            objectName: "voiceListenToggle"
            anchors.verticalCenter: parent.verticalCenter
            implicitWidth: Math.ceil(contentItem.implicitWidth) + leftPadding + rightPadding
            width: implicitWidth; height: 23
            leftPadding: 5; rightPadding: 5; topPadding: 0; bottomPadding: 0
            visible: bar.armed
            text: bar.voice?.capturing ? (bar.alwaysListening ? qsTr("Mute") : qsTr("Finish")) : qsTr("Listen")
            font.pixelSize: 10
            Accessible.name: bar.voice?.capturing ? (bar.alwaysListening ? qsTr("Mute microphone") : qsTr("Finish command")) : qsTr("Listen")
            ToolTip.visible: hovered; ToolTip.text: Accessible.name
            onClicked: bar.listenButton()
        }
        ThemedIconButton {
            id: mic
            display: AbstractButton.TextBesideIcon
            objectName: "localVoiceMic"

            anchors.verticalCenter: parent.verticalCenter
            // (an icon button's own is as wide as an icon)
            implicitWidth: Math.ceil(implicitContentWidth) + leftPadding + rightPadding
            width: implicitWidth
            height: 23
            topPadding: 0; bottomPadding: 0
            leftPadding: 8; rightPadding: 8
            spacing: 5
            hoverEnabled: true
            focusPolicy: Qt.StrongFocus
            enabled: bar.available && (bar.alwaysListening || (!bar.pendingReview && (bar.voice?.listening || !bar.inFlight)))
            readonly property bool listening: !!bar.voice && bar.voice.listening
            readonly property string stateLabel: bar.displayState
            text: bar.displayState
            palette.buttonText: listening ? AppTheme.text : AppTheme.textMuted
            icon.source: "qrc:/icons/local-mic.svg"
            icon.width: 12
            icon.height: 12
            icon.color: bar.voice?.capturing || listening ? AppTheme.error : bar.inFlight ? AppTheme.success
                         : hovered || activeFocus ? AppTheme.text : AppTheme.textMuted
            font.pixelSize: 11
            Accessible.name: bar.alwaysListening ? qsTr("Microphone: %1").arg(bar.displayState) : listening ? qsTr("Recording") :
                  bar.inFlight ? qsTr("Working locally. Escape cancels") :
                  bar.armed ? qsTr("Hold to talk. Release to submit. Escape cancels") : qsTr("Enable local push to talk")
            Accessible.description: bar.runOnRelease ? (Preferences.voiceConfirmConsequences ? qsTr("Clear commands run on release. Selected actions ask first.") : qsTr("Clear commands run on release."))
                                                       : qsTr("Speech stays local. Commands require review.")
            ToolTip.visible: hovered && !bar.inFlight
            ToolTip.delay: 450
            readonly property string gestureHint: !bar.armed ? qsTr("Set up local voice") :
                bar.alwaysListening ? (bar.toggleGesture ? qsTr("Press %1 or the mic to mute or unmute").arg(bar.voiceKeyLabel || qsTr("the voice key"))
                                                         : qsTr("Hold %1 or the mic to mute").arg(bar.voiceKeyLabel || qsTr("the voice key"))) :
                bar.toggleGesture ? qsTr("Press %1 or the mic to start or finish").arg(bar.voiceKeyLabel || qsTr("the voice key")) :
                                    qsTr("Hold %1 or the mic to talk").arg(bar.voiceKeyLabel || qsTr("the voice key"))
            ToolTip.text: qsTr("Voice (Experimental): %1").arg(gestureHint)
            background: Rectangle {
                radius: AppTheme.controlRadius
                border.width: 1
                border.color: mic.listening ? AppTheme.error : mic.activeFocus ? AppTheme.focus : AppTheme.border
                color: mic.listening ? AppTheme.errorSoft : mic.down ? AppTheme.controlPressed
                       : mic.hovered ? AppTheme.controlHover : mic.enabled && bar.armed ? AppTheme.accentSoft : AppTheme.panel
            }
            // Never let AbstractButton synthesize mic presses from playback Space.
            Keys.priority: Keys.BeforeItem
            Keys.onPressed: event => { if (event.key === Qt.Key_Space) event.accepted = true }
            Keys.onReleased: event => { if (event.key === Qt.Key_Space) event.accepted = true }
            Rectangle {
                height: 2; radius: 1; x: 3; y: parent.height-3
                width: Math.max(1,(parent.width-6)*(bar.voice?.inputLevel || 0))
                visible: !!bar.voice?.capturing; color: AppTheme.success
            }
            onPressed: bar.pressMic()
            onReleased: bar.releaseMic()
            onCanceled: if (bar.voice?.listening) bar.cancel()
            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: bar.openOptions()
            }
        }

    }

    Connections {
        target: bar.voice?.modelInstaller || null
        function onFinished(ok) {
            if(ok) { modelDownload.close(); if(bar.armed){if(bar.voice.reloadInstalled)bar.voice.reloadInstalled();else bar.voice.prepare()} }
        }
    }
    Dialog {
        id: modelDownload; objectName: "localVoiceModelDownload"
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        closePolicy: Popup.NoAutoClose
        title: qsTr("Enable local voice")
        width: Math.min(380, parent ? Math.max(220,parent.width-24) : 360)
        contentItem: Column {
            spacing: 10
            Label {
                objectName: "voiceDownloadOffer"
                width: parent.width; wrapMode: Text.Wrap
                text: qsTr("Download %1 (%2 MB)? After installation, voice works offline.")
                    .arg(bar.voice?.modelInstaller?.modelName || qsTr("the speech model"))
                    .arg(((bar.voice?.modelInstaller?.downloadBytes || 0)/1000000).toFixed(1))
            }
            Label {
                objectName: "voiceExperimentalNotice"
                width: parent.width; wrapMode: Text.Wrap
                color: AppTheme.textMuted
                text: bar.commandKeyLabel
                      ? qsTr("Voice is experimental: it may mishear or not understand a phrase. You can type the same commands with %1.").arg(bar.commandKeyLabel)
                      : qsTr("Voice is experimental: it may mishear or not understand a phrase. You can type the same commands in Local commands.")
            }
            Label {
                width: parent.width;wrapMode: Text.Wrap
                visible: text.length>0; text: bar.voice?.recognizerNotice || ""
            }
            ThemedButton {
                objectName: "voiceChooseSmallerModel"
                visible: !!bar.voice?.modelInstaller?.canChooseFallback
                flat: true; text: qsTr("Use the smaller Moonshine model instead")
                onClicked: bar.voice.modelInstaller.selectFallback()
            }
            ProgressBar {objectName:"localVoiceDownloadProgress";width:parent.width;from:0;to:100;
                visible:!!bar.voice?.modelInstaller?.busy;value:bar.voice?.modelInstaller?.progress || 0}
            Label {width:parent.width;wrapMode:Text.Wrap;visible:!!text;text:bar.voice?.modelInstaller?.error || ""}
            Row {
                spacing: 8
                ThemedButton {objectName:"localVoiceDownloadAccept";highlighted:true;text:qsTr("Download");enabled:!bar.voice?.modelInstaller?.busy;
                    onClicked:bar.voice?.modelInstaller?.startDownload()}
                ThemedButton {objectName:"localVoiceDownloadCancel";text:qsTr("Cancel");onClicked:{
                    bar.voice?.modelInstaller?.cancel();modelDownload.close();bar.disarm()
                }}
            }
        }
    }

    Popup {
        id: choicePopup
        objectName: "localVoiceAlternativeCard"
        parent: Overlay.overlay
        modal: false; focus: false
        closePolicy: Popup.NoAutoClose
        padding: 8
        width: Math.min(360, Math.max(220, parent ? parent.width-20 : 320))
        x: Math.max(4, Math.min(parent ? parent.width-width-4 : 4, bar.mapToItem(parent,0,0).x))
        y: Math.max(4, Math.min(parent ? parent.height-height-4 : 4, bar.mapToItem(parent,0,bar.height).y+3))
        contentItem: Column {
            spacing: 2
            Label { text: bar.alternateHint || bar.alternateOffer.message || qsTr("Which option?"); font.bold: true; padding: 4 }
            Repeater {
                model: bar.alternateOffer.choices || []
                delegate: ThemedToolButton {
                    required property var modelData
                    required property int index
                    objectName: "localVoiceAlternative"+index
                    text: (index+1)+". "+modelData.text
                    width: parent.width
                    font.bold: index===0 && bar.alternateOffer.top_available!==false
                    onClicked: bar.finishAlternative(bar.backend.clickAlternative(bar.alternateOffer.offer,index,bar.cueMode===0))
                }
            }
            ThemedToolButton { objectName: "localVoiceAlternativeCancel"; text: qsTr("Cancel"); onClicked: bar.cancel() }
        }
    }

    Popup {
        id: options
        objectName: "localVoiceOptions"
        onOpened: if (bar.voice?.monitoring) bar.voice.cancel()
        onClosed: bar.scheduleMonitor()
        parent: bar
        x: Math.max(6 - bar.mapToItem(null, 0, 0).x, bar.width - width)
        y: bar.height + 5
        width: 248
        padding: 10
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: GlassPopupBackground {}
        contentItem: Column {
            spacing: 5
            Label {
                width: parent.width
                text: qsTr("Voice input (Experimental)")
                color: AppTheme.text
                font.bold: true
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Audio stays here. Always listen can act on nearby speech while this window is active.")
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
            ThemedButton {
                width: parent.width; highlighted: !bar.alwaysListening
                text: qsTr("Push to talk · listen on demand")
                onClicked: bar.switchMode(false)
            }
            ThemedButton {
                width: parent.width; highlighted: bar.alwaysListening
                text: qsTr("Always listen · pause to finish")
                onClicked: bar.switchMode(true)
            }
            ThemedButton {
                width: parent.width; flat: true; text: qsTr("Voice preferences…")
                onClicked: { options.close(); bar.configurePreferences() }
            }
            ThemedButton {
                width: parent.width
                visible: !!bar.outcome.status && !bar.inFlight
                text: qsTr("Last response…")
                onClicked: {
                    options.close()
                    bar.openDetails()
                }
            }
            ThemedButton {
                width: parent.width
                visible: bar.armed
                text: qsTr("Turn off voice")
                onClicked: bar.disarm()
            }
        }
    }
}
