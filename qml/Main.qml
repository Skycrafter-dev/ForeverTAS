import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Layouts
import QtQml.Models
import QtQuick3D
import QtQuick.Effects
import QtCore
import "settings"
import ForeverTAS.Viewer 1.0

ApplicationWindow {
    id: window

    // Keep dock shells available to the layout manager. Build the heavier
    // controls only on first presentation, then preserve edits and scroll
    // across tab switches. A disabled feature still releases its contents.
    component DeferredDockBody: Loader {
        required property bool presented
        property bool available: true
        property bool visited: false
        onPresentedChanged: if (presented) visited = true
        Component.onCompleted: if (presented) visited = true
        asynchronous: true
        active: available && visited
    }

    // The tabs (docs/TABS.md): the window shows the active one, its search
    // (controller) and its race viewer.
    required property var tabs
    readonly property var session: tabs.current
    readonly property var controller: session.controller
    readonly property var viewer: session.viewer
    // Run codes and settings codes (docs/TABS.md): copy, paste, built-in setups
    readonly property var shareCodes: tabs.shareCodes
    // Yours and the built-in setups; the Setups window edits one through
    // setups.editor
    readonly property var setups: tabs.setups
    // What the settings being edited would try (the tab's, or the setup's in
    // the Setups window): the base's score, attempts drawn on the race view
    readonly property var attemptPreview: tabs.attemptPreview
    readonly property string attemptPreviewText: !attemptPreview || !attemptPreview.enabled ? ""
        : attemptPreview.working ? qsTr("Trying a few attempts...")
        : attemptPreview.attempts === 0 ? ""
        : attemptPreview.scoredAttempts === 0
          ? qsTr("Base: %1 · none of %2 attempts scored").arg(attemptPreview.baseText).arg(attemptPreview.attempts)
          : qsTr("Base: %1 · best of %2 attempts: %3").arg(attemptPreview.baseText)
                .arg(attemptPreview.attempts).arg(attemptPreview.bestText)
    Binding {
        target: window.attemptPreview
        property: "controller"
        value: window.targetController
    }
    Binding {
        target: window.attemptPreview
        property: "viewer"
        value: window.viewer
    }
    // the car's shapes, for a car pose's wheel kept on a point
    Binding {
        target: window.controller.poseTargets
        property: "carShapes"
        value: window.viewer.carEllipsoids
    }
    Binding {
        target: window.targetController.poseTargets
        property: "carShapes"
        value: window.viewer.carEllipsoids
        when: window.targetController !== window.controller
    }
    // While the Setups window is open, this tab's own settings and Start wait
    // (disabled), and the race view shows and edits the setup's target
    // (its shapes, windows and point).
    readonly property bool setupsEditing: setupsDialog.visible
    readonly property var targetController: setupsEditing && setups && setups.editor ? setups.editor
                                                                                    : window.controller
    property var updater: null
    property var shutdown: null
    // The session log (Help > Open log folder).
    property var logs: null
    // The MCP bridge (Edit > Preferences > MCP).
    property var mcp: null
    property var voiceModules: null
    property var localControl: null
    property var localVoice: null
    // Other machines searching for this one (docs/REMOTE.md)
    property var remote: null
    // TAS together (TogetherLink, docs/REMOTE.md): the session, tied to the tabs
    property var together: null
    // a GPU's own settings: its backend, or "GPU" with its card ticked
    onClosing: close => {
        // (what is typed is saved with the rest)
        window.commitDrafts(true)
        dockSpace.flushState()
        window.saveShownView()
        if (windowSaveTimer.running)
            window.saveWindow()
        if (lookSaveTimer.running)
            window.saveLook()
        if (shutdown && !shutdown.requestClose()) {
            close.accepted = false
            shutdownDialog.open()
        } else if (shutdown && shutdown.finish()) {
            close.accepted = false   // (the process ends with the window still there)
        }
    }
    Connections {
        target: window.shutdown
        function onReadyToClose() {
            // (asked through onClosing, which saves the window as it is now)
            shutdownDialog.close()
            window.close()
        }
    }
    GlassDialog {
        id: shutdownDialog
        objectName: "shutdownDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(460, window.uiWidth - 32)
        title: qsTr("Closing ForeverTAS")
        modal: true
        closePolicy: Popup.NoAutoClose
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: window.shutdown && window.shutdown.delayed
                    ? qsTr("Background work has not stopped yet. You can keep waiting or force exit. Force exit discards any unfinished result; already saved history is retained.")
                    : qsTr("Stopping background work and saving settings...")
            }
            ThemedButton {
                objectName: "forceExitButton"
                Layout.alignment: Qt.AlignRight
                visible: window.shutdown && window.shutdown.delayed
                text: qsTr("Force exit")
                onClicked: window.shutdown.forceExit()
            }
        }
    }

    // After a session that crashed or was closed by force: where its log is.
    GlassDialog {
        id: previousSessionDialog
        objectName: "previousSessionDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(480, window.uiWidth - 32)
        title: window.logs && window.logs.previousSessionCrashed
               ? qsTr("ForeverTAS crashed last time")
               : qsTr("ForeverTAS did not close normally last time")
        modal: true
        Component.onCompleted: {
            if (window.logs && window.logs.previousSessionLog.length > 0)
                open()
        }
        onClosed: if (window.logs) window.logs.dismissPreviousSession()
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("If something went wrong, send its log to the developer: it shows what happened.\n%1")
                      .arg(window.logs ? window.logs.previousSessionLog : "")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                ThemedButton {
                    objectName: "previousSessionOpenLogsButton"
                    text: qsTr("Open log folder")
                    onClicked: window.logs.openFolder()
                }
                ThemedButton {
                    objectName: "previousSessionCloseButton"
                    text: qsTr("Close")
                    onClicked: previousSessionDialog.close()
                }
            }
        }
    }

    // The render mode chosen last time (Graphics > Render), while this
    // computer still offers it; else the best it has: In-game, Simplified
    // (the render module's flat map), Neutral. In eco mode In-game is only
    // ever picked by hand, never at the start.
    readonly property string savedRenderMode: String(Preferences.uiSetting("renderMode", ""))
    readonly property bool inGameAtStart: moduleRenderView.available && !Preferences.ecoMode
    readonly property bool savedRenderModeOffered:
        (savedRenderMode === "module" && inGameAtStart)
        || (savedRenderMode === "simplified" && flatMap.available)
        || savedRenderMode === "neutral" || savedRenderMode === "collision"
        || savedRenderMode === "wireframe" || savedRenderMode === "material-debug"
    property string renderMode: savedRenderModeOffered ? savedRenderMode
                                : inGameAtStart ? "module"
                                : flatMap.available ? "simplified" : "neutral"
    ManualWindow { id: manualWindow }
    GuideOverlay {}

    VideoExportDialog {
        id: videoExportDialog
        objectName: "videoExportDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440, window.uiWidth - 32)
        viewer: window.viewer
    }
    property bool codeEditorExpanded: false
    // In-game draws the map; until its first frame, and for the depth that
    // hides what is behind the map, the Simplified map stands in.
    readonly property bool flatMapShown: renderMode === "simplified" || renderMode === "module"
    readonly property bool simplifiedGameCar: Preferences.simplifiedGameCar
    readonly property bool simplifiedGameCarAvailable: renderMode === "simplified" && flatMap.vehicleMeshes.length > 0
    readonly property bool simplifiedCarShown: simplifiedGameCar && simplifiedGameCarAvailable
    readonly property bool texturedWireframe: Preferences.texturedWireframe
    readonly property bool nativeWireframe: renderMode === "module" && moduleRenderView.trackWireframeAvailable
    // Keep collision lines on the Simplified stand-in until In-game draws,
    // or when using an older module. Never composite both line sets.
    readonly property bool texturedWireframeShown: flatMapShown && texturedWireframe
                                                    && !(nativeWireframe && moduleMapShown)
    // Why the map loaded can't be drawn as picked (In-game, Simplified):
    // said in a notice, the Neutral map drawn meanwhile.
    readonly property string mapDrawProblem: !window.viewer.loaded ? ""
        : renderMode === "simplified" ? flatMap.error
        : renderMode === "module" && !moduleRenderView.ready && !moduleRenderView.loading
          ? moduleRenderView.status : ""
    readonly property bool moduleMapShown: renderMode === "module"
                                           && moduleRenderView.ready
    Binding {
        target: window.localControl
        property: "voiceInGameWireframeReady"
        value: !!window.viewer && window.viewer.loaded && !window.viewer.loading
               && window.nativeWireframe && window.moduleMapShown
        when: !!window.localControl
        restoreMode: Binding.RestoreNone
    }

    Binding {
        target: window.localControl
        property: "voiceSimplifiedRealCarReady"
        value: !!window.viewer && window.viewer.loaded && !window.viewer.loading
               && window.simplifiedGameCarAvailable
        when: !!window.localControl
        restoreMode: Binding.RestoreNone
    }

    // The render module draws the selected run's car as the game does,
    // in place of ForeverTAS's.
    property bool moduleGameCar: String(Preferences.uiSetting(
                                     "moduleGameCar", true)) !== "false"
    readonly property bool moduleCarShown: moduleMapShown && moduleGameCar
    readonly property real measuredFps: rasterMapView.renderStats.fps
    readonly property var settingsWheelRedirectorObject:
        settingsWheelRedirector

    EditHistory {
        id: editHistory
        objectName: "editHistory"
        property var historyTab: window.session
        onHistoryTabChanged: editHistory.setTabSources(historyTab)
        Component.onCompleted: editHistory.setTabSources(historyTab)
    }

    // a new base script into its editor (unless what is typed there is not stored yet)
    Connections {
        target: window.controller
        function onTriggerRemovalRefused(message) { shareCodeNotice.show(message, true) }
        function onBaseInputScriptChanged() {
            if (editHistory.restoring || !baseInputScriptArea.modified)
                window.showBaseInputScript(true)
        }
    }

    function runColor(index) {
        return AppTheme.runColor(index)
    }

    function visualStyle(id, defaults) {
        return viewer.visualStyleOr(id, defaults, viewer.visualStyleRevision)
    }

    function overlayWindowRange(id) {
        if (id === "evaluation:window")
            return evaluationOverlay.windowRange("evaluation", -1)
        const index = Number(id.slice("modifier:".length))
        return evaluationOverlay.windowRange("modifier", index)
    }

    // The search whose base the editor shows: what is typed there is stored
    // in it, whichever tab is shown by then.
    property QtObject baseEditorController: null
    function showBaseInputScript(keepView) {
        window.baseEditorController = window.controller
        const editor = baseInputScriptArea
        const pane = editor.flickable
        const script = window.controller.baseInputScript
        if (keepView) {
            const origin = editor.replaceTextKeepingView(script)
            pane.contentX = Math.max(0, Math.min(origin.x, editor.width - pane.width))
            pane.contentY = Math.max(0, Math.min(origin.y, editor.height - pane.height))
        } else {
            editor.text = script
            pane.contentX = 0
            pane.contentY = 0
        }
        editor.modified = false
    }

    function commitBaseInputScript() {
        const owner = window.baseEditorController
        if (!owner || !baseInputScriptArea.modified)
            return
        const script = baseInputScriptArea.text
        if (owner.baseInputScript !== script)
            owner.baseInputScript = script
        // (a TAS whose file cannot be read refuses it: still to be stored)
        baseInputScriptArea.modified = owner.baseInputScript !== script
    }

    // Stores what is typed but not stored yet (a base, a whiteboard note, a
    // number, gates) while the tab it was typed for is still the shown one.
    // The fields store it as they lose the focus. A dialog's fields are not
    // the tab's: they keep it, except when the window closes (all).
    function commitDrafts(all) {
        window.commitBaseInputScript()
        whiteboardOverlay.commitTextEntry()
        const field = window.activeFocusItem
        if (!field || field === baseInputScriptArea || typeof field.selectAll !== "function")
            return
        for (let item = field; !all && item; item = item.parent) {
            if (item === Overlay.overlay)
                return
        }
        field.focus = false
    }

    function focusedTextEditor() {
        const item = window.activeFocusItem
        return item && typeof item.undo === "function" ? item : null
    }

    // In the base's box with nothing typed to take back, the base's own
    // earlier version (a kept result, a run used as base), not the app's
    // last edit.
    readonly property bool baseUndoFocused:
        window.activeFocusItem === baseInputScriptArea && !baseInputScriptArea.canUndo
    readonly property bool canUndoEdit:
        !window.controller.running
        && !window.viewer.manualDriving
        && editHistory.gestureDepth === 0
        && (window.baseUndoFocused ? window.controller.canUndoBaseInputScript
            : editHistory.canUndo || (window.focusedTextEditor()?.canUndo ?? false))
    readonly property bool canRedoEdit:
        !window.controller.running
        && !window.viewer.manualDriving
        && editHistory.gestureDepth === 0
        && (editHistory.canRedo
            || (window.focusedTextEditor()?.canRedo ?? false))

    function undoEdit() {
        const editor = window.focusedTextEditor()
        if (editor?.canUndo)
            editor.undo()
        else if (window.baseUndoFocused)
            window.controller.undoBaseInputScript()
        else
            editHistory.undo()
    }

    function redoEdit() {
        const editor = window.focusedTextEditor()
        if (editor?.canRedo)
            editor.redo()
        else
            editHistory.redo()
    }

    onActiveChanged: {
        if (!active) {
            window.viewer.releaseManualInputs()
            window.viewer.cancelRewind()
            viewport.releaseFreeMovement()
        }
    }

    Binding {
        target: window.viewer.gamepad
        property: "active"
        value: window.active && Preferences.viewerVisible &&
               (!window.shutdown || !window.shutdown.closing) &&
               !preferencesDialog.visible &&
               (window.viewer.manualDriving ||
                (window.viewer.takeOverOnInput && window.viewer.playing))
    }

    Component.onCompleted: {
        // the Help panel follows the pointer and the focus here
        Help.watch(window)
        if (window.localControl)
            window.localControl.watchGuidedInput(window)
        // the guided first run rings controls of this window
        Guide.attach(window, window.tabs, dockSpace.layout)
        // Some window systems place a new window themselves: put it back
        // once it is up too.
        window.placeSavedWindow()
        Qt.callLater(window.placeSavedWindow)
        Qt.callLater(function() {
            if (window.shownSession !== window.session) {
                window.shownSession = window.session
                window.restoreShownView()
            }
        })
    }

    // ---- tabs: the window follows the active one -------------------------------
    // The session shown, kept until the next one is (its camera is saved
    // with it).
    property var shownSession: null
    // A tab's map loads off the UI thread; its initial camera must wait
    // for the scene it belongs to, not a previous map or a blank viewport.
    property var pendingViewRestore: null
    // The camera of the race view, as a tab keeps it.
    function captureView() {
        const p = viewport.freeCameraPosition
        const c = viewport.cuboidFocusCenter
        return {
            orbitYaw: viewport.orbitYaw, orbitPitch: viewport.orbitPitch,
            orbitDistance: viewport.orbitDistance, fieldOfView: viewport.cameraFieldOfView,
            freeCamera: viewport.freeCamera, orbitalCamera: viewport.orbitalCamera,
            free: [p.x, p.y, p.z], cuboidFocused: viewport.cuboidFocused,
            focus: [c.x, c.y, c.z], hasObjectFocus: viewport.hasObjectFocus,
            mapKey: window.shownSession.viewer.loadedMapKey
        }
    }
    function hasSavedView(state) {
        return state && Number.isFinite(state.orbitYaw) && Number.isFinite(state.orbitPitch)
            && Number.isFinite(state.orbitDistance) && Number.isFinite(state.fieldOfView)
            && state.free && state.free.length === 3 && Array.from(state.free).every(Number.isFinite)
            && state.focus && state.focus.length === 3 && Array.from(state.focus).every(Number.isFinite)
    }
    function restoreView(state) {
        if (!window.hasSavedView(state) || (state.mapKey && state.mapKey !== window.viewer.loadedMapKey))
            return false
        viewport.releaseFreeMovement()
        viewport.orbitYaw = state.orbitYaw
        viewport.orbitPitch = state.orbitPitch
        viewport.orbitDistance = state.orbitDistance
        viewport.cameraFieldOfView = state.fieldOfView
        viewport.freeCamera = state.freeCamera
        viewport.orbitalCamera = state.orbitalCamera
        viewport.freeCameraPosition = Qt.vector3d(state.free[0], state.free[1], state.free[2])
        viewport.cuboidFocused = state.cuboidFocused
        viewport.cuboidFocusCenter = Qt.vector3d(state.focus[0], state.focus[1], state.focus[2])
        viewport.hasObjectFocus = state.hasObjectFocus
        return true
    }
    function restoreShownView() {
        const tab = window.shownSession
        const state = tab.viewState
        const replayPath = tab.controller.replayPath
        window.pendingViewRestore = null
        if (window.hasSavedView(state) && replayPath) {
            if (!tab.viewer.isMapLoaded(Preferences.packsDirectory, replayPath)) {
                window.pendingViewRestore = {tab: tab, replayPath: replayPath, state: state}
            } else if (window.restoreView(state)) {
                return
            }
        }
        viewport.resetCameraFocus()
    }
    function sceneReady() {
        const pending = window.pendingViewRestore
        if (pending && pending.tab === window.session && pending.replayPath === window.controller.replayPath) {
            if (!window.viewer.isMapLoaded(Preferences.packsDirectory, pending.replayPath))
                return
            window.pendingViewRestore = null
            if (window.restoreView(pending.state))
                return
        } else {
            window.pendingViewRestore = null
        }
        viewport.resetCameraFocus()
    }
    function saveShownView() {
        const tab = window.shownSession
        if (!tab || (window.pendingViewRestore && window.pendingViewRestore.tab === tab)
            || !tab.viewer.isMapLoaded(Preferences.packsDirectory, tab.controller.replayPath))
            return
        tab.viewState = window.captureView()
    }
    Connections {
        target: window.tabs
        function onLeavingCurrent() { window.commitDrafts(false) }
        function onCurrentChanged() {
            if (window.shownSession === window.session)
                return
            window.saveShownView()
            window.shownSession = window.session
            window.showBaseInputScript()
            attemptsPanel.canUndoKeep = false
            window.restoreShownView()
        }
    }

    Connections {
        target: window.viewer

        function onSceneChanged() {
            window.sceneReady()
        }
    }

    // The window opens as it was last closed: its size and place when not
    // maximized, and whether it was maximized or full screen.
    readonly property var savedWindow: {
        try {
            const saved = JSON.parse(String(Preferences.uiSetting("window", "")))
            return saved && saved.width > 0 && saved.height > 0 ? saved : null
        } catch (error) {
            return null
        }
    }
    property rect normalGeometry: savedWindow
        ? Qt.rect(savedWindow.x, savedWindow.y, savedWindow.width, savedWindow.height)
        : Qt.rect(0, 0, 1420, 820)
    // (first start: maximized on a screen too small for the default size, else the window would reach under
    // the taskbar, its bottom out of reach)
    property string windowState: savedWindow && savedWindow.state ? savedWindow.state
        : Screen.desktopAvailableWidth < normalGeometry.width || Screen.desktopAvailableHeight < normalGeometry.height
            ? "maximized" : "normal"
    // What View > Full screen goes back to.
    property string stateBeforeFullScreen: savedWindow && savedWindow.before === "maximized"
                                           ? "maximized" : "normal"
    function toggleFullScreen() {
        if (visibility === Window.FullScreen) {
            visibility = stateBeforeFullScreen === "maximized" ? Window.Maximized : Window.Windowed
        } else {
            stateBeforeFullScreen = visibility === Window.Maximized ? "maximized" : "normal"
            visibility = Window.FullScreen
        }
    }
    width: normalGeometry.width
    height: normalGeometry.height
    minimumWidth: Preferences.viewerVisible ? 1240 : 390
    minimumHeight: 580
    // The app shows it once the window has its graphics device.
    property bool shown: true
    // (visibility alone: with visible bound too, Qt warns of a conflict)
    visibility: !shown ? Window.Hidden
                : windowState === "maximized" ? Window.Maximized
                : windowState === "fullscreen" ? Window.FullScreen
                : Window.Windowed
    // Puts the window back where it was, if a screen is still there (a
    // monitor may be gone; screens of unknown size count as there).
    function placeSavedWindow() {
        if (!savedWindow || window.visibility !== Window.Windowed && window.visible)
            return
        const r = savedWindow
        let known = false
        for (const screen of Qt.application.screens) {
            if (screen.width <= 0 || screen.height <= 0)
                continue
            known = true
            if (r.x + 40 < screen.virtualX + screen.width && r.x + r.width - 40 > screen.virtualX
                    && r.y >= screen.virtualY - 8 && r.y + 40 < screen.virtualY + screen.height) {
                known = false
                break
            }
        }
        if (known)
            return
        window.x = r.x
        window.y = r.y
    }
    onXChanged: windowSaveTimer.restart()
    onYChanged: windowSaveTimer.restart()
    onVisibilityChanged: windowSaveTimer.restart()
    // Saved once the window settles (while it maximizes, its size can
    // change before its state does), and each save rewrites the settings
    // file.
    Timer {
        id: windowSaveTimer
        interval: 500
        onTriggered: window.saveWindow()
    }
    function saveWindow() {
        windowSaveTimer.stop()
        if (visibility === Window.Windowed) {
            if (width < minimumWidth || height < minimumHeight)
                return
            normalGeometry = Qt.rect(x, y, width, height)
            windowState = "normal"
        } else if (visibility === Window.Maximized) {
            windowState = "maximized"
        } else if (visibility === Window.FullScreen) {
            windowState = "fullscreen"
        } else {
            return
        }
        const r = normalGeometry
        Preferences.setUiSetting("window", JSON.stringify({
            x: r.x, y: r.y, width: r.width, height: r.height, state: windowState,
            before: stateBeforeFullScreen
        }))
    }
    title: qsTr("ForeverTAS")
    color: AppTheme.window

    Connections {
        target: window.updater
        function onUpdateAvailableChanged() {
            if (window.updater.updateAvailable)
                updateDialog.open()
        }
    }

    GlassDialog {
        id: updateDialog
        objectName: "updateDialog"
        anchors.centerIn: parent
        modal: true
        width: Math.min(560, window.uiWidth - 48)
        title: qsTr("Update")
        closePolicy: window.updater && window.updater.downloading
                     ? Popup.NoAutoClose : Popup.CloseOnEscape

        contentItem: ColumnLayout {
            spacing: 12

            Label {
                Layout.fillWidth: true
                text: window.updater && window.updater.updateAvailable
                      ? qsTr("ForeverTAS %1 is available. You have %2.")
                            .arg(window.updater.latestVersion)
                            .arg(Qt.application.version)
                      : window.updater && (window.updater.checking || window.updater.manualChecking)
                        ? qsTr("Checking for updates…")
                        : window.updater && window.updater.manualCheckNote.length > 0
                          ? "" : qsTr("ForeverTAS is up to date.")
                visible: text.length > 0
                color: AppTheme.text
                wrapMode: Text.WordWrap
            }

            // Help > Check for updates: why it could not check, or that this
            // copy cannot install the update
            Label {
                objectName: "manualUpdateCheckNote"
                Layout.fillWidth: true
                visible: text.length > 0 && !(window.updater && window.updater.manualChecking)
                text: window.updater ? window.updater.manualCheckNote : ""
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }

            ProgressBar {
                Layout.fillWidth: true
                visible: window.updater && window.updater.downloading
                from: 0
                to: 100
                value: window.updater ? window.updater.downloadProgress : 0
            }

            Label {
                Layout.fillWidth: true
                visible: window.updater && window.updater.downloading
                text: window.updater
                      ? qsTr("Downloading %1%").arg(window.updater.downloadProgress)
                      : ""
                color: AppTheme.textMuted
            }

            Label {
                Layout.fillWidth: true
                visible: window.updater && window.updater.errorMessage.length > 0
                text: window.updater ? window.updater.errorMessage : ""
                color: AppTheme.error
                wrapMode: Text.WordWrap
            }
        }

        footer: DialogButtonBox {
            spacing: 8

            ThemedButton {
                // (a copy that can't install it gets it there)
                text: window.updater && window.updater.updateAvailable && !window.updater.supported
                      ? qsTr("Download page") : qsTr("Release notes")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: Qt.openUrlExternally(window.updater.releaseUrl)
            }

            ThemedButton {
                text: window.updater && window.updater.downloading
                      ? qsTr("Cancel download") : qsTr("Later")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    if (window.updater && window.updater.downloading)
                        window.updater.cancelDownload()
                    else
                        updateDialog.close()
                }
            }

            ThemedButton {
                objectName: "installUpdateButton"
                text: qsTr("Install")
                highlighted: true
                visible: !window.updater || window.updater.supported
                enabled: window.updater && window.updater.updateAvailable
                         && !window.updater.downloading
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: window.updater.downloadAndInstall()
            }

            background: Rectangle { color: AppTheme.panel }
        }
    }

    function pickComparisonReplay() {
        const owner = window.viewer
        const context = owner.comparisonSourceContext()
        if (!context.length) return
        const path = window.controller.chooseComparisonReplay()
        if (path.length && window.viewer === owner && owner.comparisonSourceContext() === context)
            owner.loadComparison(path)
    }
    function openComparisonInputs() {
        if (!window.viewer.isMapLoaded(Preferences.packsDirectory, window.controller.replayPath))
            return
        const owner = window.viewer
        const map = owner.loadedMapKey
        if (comparisonInputs.owner !== owner || comparisonInputs.map !== map)
            comparisonScript.text = ""
        comparisonInputs.owner = owner
        comparisonInputs.map = map
        comparisonInputs.context = owner.comparisonSourceContext()
        if (comparisonInputs.context.length) comparisonInputs.open()
    }
    GlassDialog {
        id: comparisonInputs
        objectName: "comparisonInputsDialog"
        property var owner: null
        property string map: ""
        property string context: ""
        anchors.centerIn: parent
        modal: true
        width: Math.min(540, window.uiWidth - 40)
        title: qsTr("Compare with inputs")
        function applyScript(script, label) {
            if (owner !== window.viewer || !owner ||
                !owner.isMapLoaded(Preferences.packsDirectory, window.controller.replayPath)) {
                close()
                return
            }
            // Reveal the viewer's reason if the document changed behind this dialog.
            if (owner.loadComparisonInputs(script, label, context, map) || context !== owner.comparisonSourceContext())
                close()
        }
        onOpened: comparisonScript.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: qsTr("Paste a driving script to race it on this map. Your Base stays unchanged.")
                wrapMode: Text.WordWrap
                color: AppTheme.textMuted
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(170, window.uiHeight / 4)
                clip: true
                ThemedTextArea {
                    id: comparisonScript
                    objectName: "comparisonScriptEditor"
                    Accessible.name: qsTr("Comparison input script")
                    placeholderText: qsTr("Paste input script here")
                    font.family: "monospace"
                    selectByMouse: true
                    wrapMode: TextEdit.NoWrap
                }
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("To compare a saved run, right-click a result in History or a TAS in TASes.")
                color: AppTheme.textMuted
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }
        }
        footer: DialogButtonBox {
            ThemedButton {
                objectName: "compareCurrentBaseButton"
                text: qsTr("Use current Base")
                enabled: window.controller.baseInputScript.length > 0 && !window.controller.baseInputScriptError.length
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: comparisonInputs.applyScript(window.controller.baseInputScript, qsTr("Current Base"))
            }
            ThemedButton {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            ThemedButton {
                objectName: "stageVoiceComparisonDraft"
                visible: !!window.localControl
                text: qsTr("Keep for voice")
                enabled: comparisonScript.length > 0 && comparisonInputs.owner === window.viewer && !!window.localControl
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    if (window.localControl.stageComparisonDraft(comparisonScript.text, comparisonInputs.context))
                        comparisonInputs.close()
                }
            }
            ThemedButton {
                objectName: "comparePastedInputsButton"
                text: qsTr("Compare script")
                enabled: comparisonScript.length > 0
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: comparisonInputs.applyScript(comparisonScript.text, qsTr("Pasted inputs"))
            }
            background: Rectangle { color: AppTheme.panel }
        }
    }

    GlassDialog {
        id: replaceBaseInputScriptDialog

        objectName: "replaceBaseInputScriptDialog"
        anchors.centerIn: parent
        modal: true
        title: qsTr("Replace base input script?")
        onAboutToShow: replaceBaseRemember.checked = false
        onAccepted: {
            if (replaceBaseRemember.checked)
                Preferences.setAnswer("replaceBase", "replace")
            window.controller.extractReplayInputs()
        }

        footer: DialogButtonBox {
            spacing: 8

            ThemedButton {
                objectName: "confirmReplaceBaseInputButton"
                text: qsTr("Yes")
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.YesRole
            }

            ThemedButton {
                objectName: "cancelReplaceBaseInputButton"
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }


            background: Rectangle {
                color: AppTheme.panel
            }
        }

        ColumnLayout {
            width: 360
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: qsTr("Extracting replay inputs will replace the current script.")
                wrapMode: Text.WordWrap
            }
            ThemedCheckBox {
                id: replaceBaseRemember
                objectName: "replaceBaseRemember"
                text: qsTr("Don't ask again (Preferences > Questions changes it)")
            }
        }
    }

    GlassDialog {
        id: telemetryEditorDialog
        objectName: "telemetryEditorDialog"
        anchors.centerIn: parent
        modal: true
        width: Math.min(620, window.uiWidth - 48)
        title: qsTr("Scripted telemetry")
        onOpened: {
            telemetryScriptEditor.text = window.viewer.telemetryScript
            telemetryScriptEditor.forceActiveFocus()
        }
        onAccepted:
            window.viewer.telemetryScript = telemetryScriptEditor.text

        footer: DialogButtonBox {
            spacing: 8

            ThemedButton {
                objectName: "resetTelemetryScriptButton"
                text: qsTr("Reset")
                DialogButtonBox.buttonRole: DialogButtonBox.ResetRole
                onClicked:
                    telemetryScriptEditor.text =
                        window.viewer.defaultTelemetryScript
            }

            ThemedButton {
                objectName: "cancelTelemetryScriptButton"
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            ThemedButton {
                objectName: "applyTelemetryScriptButton"
                text: qsTr("Apply")
                highlighted: true
                enabled: telemetryScriptErrorLabel.text.length === 0
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }


            background: Rectangle {
                color: AppTheme.panel
            }
        }

        contentItem: ColumnLayout {
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: qsTr("Text, with values in braces: {kmh(car.speed):1} shows the speed in km/h with one decimal. Values are written as in the Conditions.")
                color: AppTheme.textMuted
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }

            ScrollView {
                id: telemetryScriptScroll
                Layout.fillWidth: true
                Layout.preferredHeight: telemetryScriptEdge.boxHeight
                Layout.bottomMargin: -parent.spacing
                clip: true

                ThemedTextArea {
                    id: telemetryScriptEditor
                    objectName: "telemetryScriptEditor"
                    color: AppTheme.text
                    selectionColor: AppTheme.accent
                    selectedTextColor: AppTheme.textOnAccent
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: TextEdit.Wrap
                    background: Rectangle {
                        color: AppTheme.surface
                        border.width: telemetryScriptEditor.activeFocus ? 2 : 1
                        border.color: telemetryScriptEditor.activeFocus
                                      ? AppTheme.focus : AppTheme.borderStrong
                        radius: 5
                    }
                }
            }
            BoxEdge {
                id: telemetryScriptEdge
                objectName: "telemetryScriptEdge"
                name: "telemetryScript"
                usualHeight: 110
                box: telemetryScriptScroll
            }

            Label {
                id: telemetryScriptErrorLabel
                objectName: "telemetryScriptErrorLabel"
                Layout.fillWidth: true
                Layout.preferredHeight: 2 * font.pixelSize * 1.4   // its place kept, empty or not
                elide: Text.ElideRight
                maximumLineCount: 2
                text: window.viewer.telemetryScriptError(
                          telemetryScriptEditor.text)
                color: AppTheme.error
                wrapMode: Text.WordWrap
            }

            ConditionReference {
                objectName: "telemetryReference"
                Layout.fillWidth: true
                listHeight: 130
                controller: window.controller
                editor: telemetryScriptEditor
                telemetry: true
            }

            Rectangle {
                Layout.fillWidth: true
                // fixed: the dialog is centred, so a preview growing with
                // its text would move the editor under the mouse
                Layout.preferredHeight: 120
                color: AppTheme.viewerOverlay
                border.width: 1
                border.color: AppTheme.viewerOverlayBorder
                radius: 6
                clip: true

                Label {
                    id: telemetryScriptPreview
                    objectName: "telemetryScriptPreview"
                    anchors.fill: parent
                    anchors.margins: 9
                    text: telemetryEditorDialog.visible
                          ? viewport.renderTelemetry(
                                telemetryScriptEditor.text) : ""
                    textFormat: Text.RichText
                    color: AppTheme.viewerOverlayText
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
            }
        }
    }

    palette {
        window: AppTheme.window
        windowText: AppTheme.text
        base: AppTheme.surface
        alternateBase: AppTheme.surfaceAlternate
        text: AppTheme.text
        brightText: AppTheme.text
        button: AppTheme.control
        buttonText: AppTheme.text
        light: AppTheme.surfaceRaised
        midlight: AppTheme.border
        mid: AppTheme.borderStrong
        dark: AppTheme.textFaint
        shadow: AppTheme.scrim
        highlight: AppTheme.accent
        highlightedText: AppTheme.textOnAccent
        placeholderText: AppTheme.textFaint
        toolTipBase: AppTheme.tooltipBackground
        toolTipText: AppTheme.tooltipText
    }

    Overlay.modal: Rectangle {
        color: AppTheme.scrim
    }

    Overlay.modeless: Rectangle {
        color: "transparent"
    }

    Shortcut {
        objectName: "saveBaseInputScriptShortcut"
        sequences: [StandardKey.Save]
        context: Qt.ApplicationShortcut
        enabled: baseInputScriptArea.activeFocus && !manualWindow.holdsKeys
        onActivated: window.commitBaseInputScript()
    }

    Shortcut {
        objectName: "undoBaseInputScriptShortcut"
        sequences: [StandardKey.Undo]
        context: Qt.ApplicationShortcut
        enabled: window.canUndoEdit && !manualWindow.holdsKeys
        onActivated: window.undoEdit()
    }

    Shortcut {
        objectName: "redoEditShortcut"
        sequences: ["Ctrl+Shift+Z", "Ctrl+Y"]
        context: Qt.ApplicationShortcut
        enabled: window.canRedoEdit && !manualWindow.holdsKeys
        onActivated: window.redoEdit()
    }


    // ---- glass UI: menus, zoom, saved look and layout -------------------------

    readonly property real menuBarHeight: 30
    // The tab bar, right under the menu bar.
    readonly property real tabBarHeight: 28
    // The text field last typed in, for Edit > Cut/Copy/Paste/Select all
    // (opening the menu takes the focus away from it).
    property Item lastTextEditor: null
    onActiveFocusItemChanged: {
        const item = window.activeFocusItem
        if (item && typeof item.selectAll === "function"
                && typeof item.paste === "function")
            window.lastTextEditor = item
    }

    function editText(action) {
        const editor = window.lastTextEditor
        if (!editor || !editor.visible)
            return
        editor.forceActiveFocus()
        editor[action]()
    }

    function setZoom(value) {
        AppTheme.userZoom = Math.round(Math.max(0.7, Math.min(1.6, value)) * 10) / 10
    }

    // Opening a file asks which TAS and which tab (OpenRunDialog): a tab
    // that searches can still open one in a new tab.
    property bool openingFile: false
    readonly property bool canOpenMap: !window.openingFile
    readonly property bool canExtractInputs: window.controller.canExtractReplayInputs
                                             && !window.viewer.loading
                                             && !window.viewer.manualDriving

    function loadMapIfReady() {
        if (packsDialog.pendingFile.length > 0) {
            const path = packsDialog.pendingFile
            packsDialog.pendingFile = ""
            if (Preferences.packsDirectory.length > 0)
                window.openFile(path)
        }
    }

    function openFile(path) {
        window.openingFile = true
        window.tabs.prepareOpen(path)
    }

    function openMapOrReplay() {
        const path = window.controller.chooseReplayFile()
        if (path.length === 0)
            return
        // (a drive going on ends, kept as an attempt)
        if (window.viewer.manualDriving)
            window.viewer.stopManualDrive()
        if (Preferences.packsDirectory.length === 0) {
            // Needed first; the file opens when the dialog closes.
            packsDialog.pendingFile = path
            packsDialog.open()
            return
        }
        window.openFile(path)
    }

    // What a tab could not do, said once.
    GlassDialog {
        id: tabNotice
        objectName: "tabNotice"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440, window.uiWidth - 32)
        modal: true
        property string text: ""
        function show(message) {
            text = message
            open()
        }
        contentItem: Label {
            text: tabNotice.text
            wrapMode: Text.WordWrap
            color: AppTheme.text
        }
        footer: DialogButtonBox {
            ThemedButton {
                text: qsTr("OK")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            background: Item {}
        }
    }

    OpenRunDialog {
        id: openRunDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440, window.uiWidth - 32)
        tabs: window.tabs
    }

    // ---- run codes and settings codes ----
    ShareCodeDialog {
        id: shareCodeDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(470, window.uiWidth - 32)
        tabs: window.tabs
        shareCodes: window.shareCodes
    }
    ShareCodeNotice {
        id: shareCodeNotice
        parent: Overlay.overlay
    }
    // why In-game or Simplified can't draw the map, said when it happens
    ShareCodeNotice {
        id: mapDrawNotice
        objectName: "mapDrawNotice"
        parent: Overlay.overlay
    }
    onMapDrawProblemChanged: if (mapDrawProblem.length > 0) mapDrawNotice.show(mapDrawProblem, true)
    // what the map holds that isn't simulated: stays until it is clicked away
    ShareCodeNotice {
        id: mapNotice
        objectName: "mapNotice"
        stays: true
        parent: Overlay.overlay
        y: parent ? parent.height - height - 28 - (mapDrawNotice.visible ? mapDrawNotice.height + 8 : 0) : 0
    }
    // what the shown tab's saved setup has to say, once (approximate search is gone)
    readonly property string setupNote: window.controller.setupNote
    onSetupNoteChanged: if (setupNote.length > 0) Qt.callLater(window.showSetupNote)
    function showSetupNote() {
        if (window.setupNote.length === 0) return
        shareCodeNotice.show(window.setupNote, false)
        window.controller.clearSetupNote()
    }
    readonly property string mapNote: window.viewer.loaded ? window.viewer.mapNote : ""
    onMapNoteChanged: {
        if (mapNote.length > 0) mapNotice.show(mapNote, true)
        else mapNotice.close()
    }
    Connections {
        target: window.shareCodes
        function onPasted() { shareCodeDialog.show() }
        function onPasteRefused(reason) { shareCodeNotice.show(reason, true) }
        function onCopied(notice) { shareCodeNotice.show(notice.message, notice.overLimit) }
        function onCopyFailed(reason) { shareCodeNotice.show(reason, true) }
        function onUsed(message) { shareCodeNotice.show(message, false) }
        function onMakingChanged() { shareCodeNotice.busy = window.shareCodes.making > 0 }
        function onOpenRequested(path) { window.openFile(path) }
    }
    // Ctrl+M: the manual, where it says more about what the Help panel shows
    Shortcut {
        objectName: "manualShortcut"
        sequence: "Ctrl+M"
        context: Qt.ApplicationShortcut
        onActivated: Manual.open(Help.manual.length > 0 ? Help.manual : "setup")
    }
    // Ctrl+V outside text fields reads a code from the clipboard
    Shortcut {
        objectName: "pasteCodeShortcut"
        sequences: [StandardKey.Paste]
        context: Qt.ApplicationShortcut
        enabled: !(window.activeFocusItem && typeof window.activeFocusItem.paste === "function")
                 && !shareCodeDialog.visible
        onActivated: window.shareCodes.pasteClipboard()
    }
    // A dropped text file (Discord's message.txt...) or text is read as a
    // code; a dropped replay or map opens like File > Open
    DropArea {
        id: codeDrop
        objectName: "codeDropArea"
        parent: window.contentItem
        anchors.fill: parent
        z: 10000
        keys: ["text/uri-list", "text/plain"]
        onEntered: drag => drag.accept(Qt.CopyAction)
        onDropped: drop => {
            drop.accept(Qt.CopyAction)
            if (drop.hasUrls && drop.urls.length > 0) {
                window.shareCodes.readFile(drop.urls[0])
            } else if (drop.hasText) {
                window.shareCodes.readText(drop.text, "drop")
            }
        }
        Rectangle {
            anchors.fill: parent
            visible: codeDrop.containsDrag
            color: AppTheme.scrim
            Label {
                anchors.centerIn: parent
                text: qsTr("Drop a run code, a settings code, a replay or a map")
                color: AppTheme.text
                font.pixelSize: 18 * AppTheme.zoom
            }
        }
    }
    Connections {
        target: window.tabs
        function onOpenReady(plan) {
            window.openingFile = false
            // nothing to choose: an empty tab, a map with no TAS yet; or
            // the choice remembered (Preferences > Questions)
            if (plan.activeTabEmpty && plan.tases.length === 0)
                window.tabs.openPrepared(plan, "new", false)
            else if (!window.tabs.openAsRemembered(plan))
                openRunDialog.show(plan)
        }
        function onOpenFailed(path, reason) {
            window.openingFile = false
            tabNotice.show(qsTr("%1 could not be opened: %2").arg(path).arg(reason))
        }
        function onRefused(reason) {
            tabNotice.show(reason)
        }
    }
    // TAS together: the session's map or someone's run, opened in a TAS and tab of yours
    Connections {
        target: window.together
        function onOpenPlan(plan) {
            if (plan.activeTabEmpty && plan.tases.length === 0)
                window.tabs.openPrepared(plan, "new", false)
            else
                openRunDialog.show(plan)
        }
        function onRefused(reason) {
            tabNotice.show(reason)
        }
        function onCopied(notice) { shareCodeNotice.show(notice.message, notice.overLimit) }
    }
    // out of the session (it ended, or this window left): what it offered to open goes
    Connections {
        target: window.together ? window.together.session : null
        function onStatusChanged() {
            const status = window.together.session.status
            if ((status === 0 || status === 4) && openRunDialog.opened && openRunDialog.plan.together === true)
                openRunDialog.close()
        }
    }
    // following someone (TAS together): the race view goes where they are, as they move
    Timer {
        interval: 200
        repeat: true
        running: window.together !== null && window.together.following.length > 0
        property string last: ""
        onRunningChanged: last = ""
        onTriggered: {
            const position = window.together.positionOf(window.together.following)
            const text = JSON.stringify(position)
            if (position.tas === undefined || text === last)
                return
            // (a tab on another map stays as it is; back on theirs, it goes on)
            if (window.goToPosition(position))
                last = text
        }
    }
    // Where this window is, for the others: the shown tab's TAS, its time and the camera (only changes are
    // sent, at most 3 a second)
    Timer {
        interval: 250
        repeat: true
        running: window.together !== null && window.together.mapReady
        onTriggered: {
            const tas = window.session ? window.session.tas : null
            if (!tas || tas.mapKey !== window.together.mapKey)
                return
            const camera = window.captureView()
            camera.preset = window.viewer.cameraPreset
            window.together.setPosition(tas.id, window.viewer.timeMs, camera)
        }
    }
    // Your own hand on the race view (its camera, a click, a placement) ends
    // following someone: else their next move would take the view back.
    function stopFollowing() {
        if (window.together !== null && window.together.following.length > 0)
            window.together.following = ""
    }
    // Goes where someone is: their time on the timeline, their camera. False
    // while the shown tab's race view is not on the session's map.
    function goToPosition(position) {
        if (!position || position.tas === undefined)
            return false
        const tas = window.session ? window.session.tas : null
        const camera = position.camera ?? {}
        if (!tas || tas.mapKey !== window.together.mapKey
                || (camera.mapKey && camera.mapKey !== window.viewer.loadedMapKey))
            return false
        if (camera.preset !== undefined)
            window.viewer.cameraPreset = camera.preset
        window.restoreView(camera)
        window.viewer.timeMs = position.time
        return true
    }

    function extractInputs() {
        if (window.controller.baseInputScript.trim().length > 0
                && Preferences.answer("replaceBase") !== "replace")
            replaceBaseInputScriptDialog.open()
        else
            window.controller.extractReplayInputs()
    }

    // Code runs the simulation debugger while its panel is on screen.
    function updateSimulationDebugger() {
        if (codePanel.onTop) {
            if (window.viewer.loaded)
                window.viewer.startSimulationDebugger()
        } else {
            window.codeEditorExpanded = false
            window.viewer.stopSimulationDebugger()
        }
    }

    // First run and View > Reset layout: Inputs over Graphics on the left,
    // Bruteforce and Code as tabs on the right, the race viewer header above
    // the race view, and the old race view overlays floating where they were.
    function defaultLayout(w, h) {
        return DockDefaults.state(w, h, AppTheme.margin, AppTheme.gap, AppTheme.headerHeight)
    }

    // Space around the panels, or none (View menu)
    Binding {
        target: AppTheme
        property: "panelGaps"
        value: Preferences.panelGaps
    }
    // The whole interface shrinks with a window smaller than the default
    // layout's, and grows back with it, up to the zoom chosen.
    Binding {
        target: AppTheme
        property: "zoom"
        value: DockDefaults.zoomFor(AppTheme.userZoom, window.width, window.height, Preferences.viewerVisible)
    }
    // The window's size in the interface's own pixels.
    readonly property real uiWidth: window.width / AppTheme.zoom
    readonly property real uiHeight: window.height / AppTheme.zoom
    onUiWidthChanged: window.fitOverlay()
    onUiHeightChanged: window.fitOverlay()
    // Zoom, glass look: saved preferences.
    QtObject {
        Component.onCompleted: {
            window.setZoom(Number(Preferences.uiSetting("zoom", 1.0)))
            AppTheme.darkening = Number(Preferences.uiSetting("glassDarkening", AppTheme.defaultDarkening))
            AppTheme.blur = Number(Preferences.uiSetting("glassBlur", AppTheme.defaultBlur))
            AppTheme.edgeBend = Number(Preferences.uiSetting("glassEdgeBend", AppTheme.defaultEdgeBend))
            AppTheme.shadowStrength = Number(Preferences.uiSetting("glassShadowStrength", AppTheme.defaultShadowStrength))
            AppTheme.shadowSize = Number(Preferences.uiSetting("glassShadowSize", AppTheme.defaultShadowSize))
            AppTheme.cornerRadius = Number(Preferences.uiSetting("glassCornerRadius", AppTheme.defaultCornerRadius))
            AppTheme.solidPanels = String(Preferences.uiSetting("glassSolid", false)) === "true"
            // Popups and dialogs live in the overlay: zoom it too.
            const overlay = window.Overlay.overlay
            overlay.transformOrigin = Item.TopLeft
            overlay.scale = Qt.binding(function() { return AppTheme.zoom })
            window.fitOverlay()
        }
    }
    function fitOverlay() {
        const overlay = window.Overlay.overlay
        const w = window.uiWidth, h = window.uiHeight
        if (!overlay)
            return
        if (overlay.width !== w)
            overlay.width = w
        if (overlay.height !== h)
            overlay.height = h
    }
    Connections {
        target: window.Overlay.overlay
        function onWidthChanged() { Qt.callLater(window.fitOverlay) }
        function onHeightChanged() { Qt.callLater(window.fitOverlay) }
    }
    Connections {
        target: AppTheme
        function onUserZoomChanged() { lookSaveTimer.restart() }
        function onDarkeningChanged() { lookSaveTimer.restart() }
        function onBlurChanged() { lookSaveTimer.restart() }
        function onEdgeBendChanged() { lookSaveTimer.restart() }
        function onShadowStrengthChanged() { lookSaveTimer.restart() }
        function onShadowSizeChanged() { lookSaveTimer.restart() }
        function onCornerRadiusChanged() { lookSaveTimer.restart() }
        function onSolidPanelsChanged() { lookSaveTimer.restart() }
    }
    // Saved once a slider stops moving: each save rewrites the settings file.
    Timer {
        id: lookSaveTimer
        interval: 500
        onTriggered: window.saveLook()
    }
    function saveLook() {
        lookSaveTimer.stop()
        Preferences.setUiSetting("zoom", AppTheme.userZoom)
        Preferences.setUiSetting("glassDarkening", AppTheme.darkening)
        Preferences.setUiSetting("glassBlur", AppTheme.blur)
        Preferences.setUiSetting("glassEdgeBend", AppTheme.edgeBend)
        Preferences.setUiSetting("glassShadowStrength", AppTheme.shadowStrength)
        Preferences.setUiSetting("glassShadowSize", AppTheme.shadowSize)
        Preferences.setUiSetting("glassCornerRadius", AppTheme.cornerRadius)
        Preferences.setUiSetting("glassSolid", AppTheme.solidPanels)
    }
    onWidthChanged: {
        Qt.callLater(window.fitOverlay)
        windowSaveTimer.restart()
    }
    onHeightChanged: {
        Qt.callLater(window.fitOverlay)
        windowSaveTimer.restart()
    }

    Shortcut {
        objectName: "openMapShortcut"
        sequences: [StandardKey.Open]
        context: Qt.ApplicationShortcut
        enabled: window.canOpenMap
        onActivated: window.openMapOrReplay()
    }

    // ---- tabs ----
    function closeTab(index) {
        const session = window.tabs.tabAt(index)
        if (!session)
            return
        if (session.controller.running && Preferences.answer("closeSearchingTab") !== "close") {
            closeTabDialog.session = session
            closeTabDialog.open()
        } else {
            window.tabs.closeTab(index)
        }
    }
    GlassDialog {
        id: closeTabDialog
        objectName: "closeTabDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(420, window.uiWidth - 32)
        modal: true
        // The tab asked about, wherever it is by the time of the answer.
        property QtObject session: null
        title: qsTr("Close %1?").arg(session ? session.name : "")
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: qsTr("This tab is searching: closing it stops its search. Its results so far stay in History.")
                wrapMode: Text.WordWrap
                color: AppTheme.text
            }
            ThemedCheckBox {
                id: closeTabRemember
                objectName: "closeTabRemember"
                text: qsTr("Don't ask again (Preferences > Questions changes it)")
            }
        }
        footer: DialogButtonBox {
            spacing: 8
            ThemedButton {
                objectName: "confirmCloseTabButton"
                text: qsTr("Close tab")
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            ThemedButton {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            background: Item {}
        }
        onAboutToShow: closeTabRemember.checked = false
        onAccepted: {
            if (closeTabRemember.checked)
                Preferences.setAnswer("closeSearchingTab", "close")
            if (session)
                window.tabs.closeTab(window.tabs.indexOf(session.id))
        }
    }
    // TAS together: ending the session for everyone can't be undone, asked first
    GlassDialog {
        id: endSessionDialog
        objectName: "togetherEndDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(420, window.uiWidth - 32)
        modal: true
        title: qsTr("End %1 for everyone?").arg(window.together ? window.together.session.name : "")
        contentItem: Label {
            text: qsTr("Everyone in it leaves and its invite stops working. This can't be undone. Your TASes stay yours.")
            wrapMode: Text.WordWrap
            color: AppTheme.text
        }
        footer: DialogButtonBox {
            spacing: 8
            ThemedButton {
                objectName: "togetherEndConfirm"
                text: qsTr("End for everyone")
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            ThemedButton {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            background: Item {}
        }
        onAccepted: window.together.closeForEveryone()
    }
    Shortcut {
        objectName: "newTabShortcut"
        sequence: "Ctrl+T"
        context: Qt.ApplicationShortcut
        // (the manual is a window of its own: its keys are not for the tabs)
        enabled: !manualWindow.holdsKeys
        onActivated: window.tabs.newTab()
    }
    Shortcut {
        objectName: "closeTabShortcut"
        sequences: [StandardKey.Close]
        context: Qt.ApplicationShortcut
        enabled: !manualWindow.holdsKeys
        onActivated: window.closeTab(window.tabs.currentIndex)
    }
    Shortcut {
        objectName: "nextTabShortcut"
        sequences: ["Ctrl+Tab", "Ctrl+PgDown"]
        context: Qt.ApplicationShortcut
        enabled: !manualWindow.holdsKeys
        onActivated: window.tabs.nextTab()
    }
    Shortcut {
        objectName: "previousTabShortcut"
        sequences: ["Ctrl+Shift+Tab", "Ctrl+Backtab", "Ctrl+PgUp"]
        context: Qt.ApplicationShortcut
        enabled: !manualWindow.holdsKeys
        onActivated: window.tabs.previousTab()
    }

    Shortcut {
        objectName: "fullScreenShortcut"
        sequence: "F11"
        context: Qt.ApplicationShortcut
        enabled: !manualWindow.holdsKeys
        onActivated: window.toggleFullScreen()
    }

    Shortcut {
        objectName: "quitShortcut"
        // (Qt's own Quit key is Ctrl+Q too, but Windows and some Linux
        // desktops have none; both at once would be ambiguous)
        sequence: "Ctrl+Q"
        context: Qt.ApplicationShortcut
        onActivated: window.close()
    }

    // Tab hides every panel while the race view has the keyboard; in forms
    // it keeps moving between fields.
    Shortcut {
        objectName: "hideAllPanelsShortcut"
        sequence: "Tab"
        context: Qt.WindowShortcut
        enabled: !window.activeFocusItem
                 || window.activeFocusItem === manualInputFocus
                 || window.activeFocusItem === window.contentItem
        onActivated: dockSpace.hideAll = !dockSpace.hideAll
    }

    Shortcut {
        objectName: "zoomInShortcut"
        sequences: [StandardKey.ZoomIn, "Ctrl+="]
        context: Qt.ApplicationShortcut
        onActivated: window.setZoom(AppTheme.userZoom + 0.1)
    }

    Shortcut {
        objectName: "zoomOutShortcut"
        sequences: [StandardKey.ZoomOut]
        context: Qt.ApplicationShortcut
        onActivated: window.setZoom(AppTheme.userZoom - 0.1)
    }

    Shortcut {
        objectName: "resetZoomShortcut"
        sequence: "Ctrl+0"
        context: Qt.ApplicationShortcut
        onActivated: window.setZoom(1.0)
    }

    // View > a panel: select and reveal it, or change its open/header/float state.
    // (floating and collapsed are its tab group's)
    component PanelMenu: GlassMenu {
        id: panelMenu
        property string panelId
        required property int index
        // Qt normally anchors a cascading submenu to its View row. That
        // row can still exist after Qt has detached it from the window
        // (e.g. closing a sibling). Keep the popup in a live window then;
        // use the actual row again as soon as it is attached.
        readonly property Item anchorRow: viewMenu.count > index ? viewMenu.itemAt(index) : null
        Binding {
            target: panelMenu
            property: "parent"
            value: panelMenu.anchorRow?.Window.window ? panelMenu.anchorRow : window.contentItem
        }
        readonly property bool open: dockSpace.layout.revision >= 0 && dockSpace.layout.isOpen(panelId)
        readonly property string group: dockSpace.layout.revision >= 0 ? dockSpace.layout.groupOf(panelId) : ""
        readonly property bool floating: open && dockSpace.layout.revision >= 0 && dockSpace.layout.isFloating(group)
        // A submenu's styled actions have no global shortcuts. Do not
        // build all of them for every dock panel before View is ever opened.
        property bool actionsCreated: false
        onAboutToShow: {
            if (actionsCreated) return
            actionsCreated = true
            for (const factory of [revealAction, shownAction, headerAction, floatingAction, collapsedAction])
                panelMenu.addItem(factory.createObject(panelMenu))
        }
        readonly property Component revealAction: ThemedMenuItem {
            objectName: "panelRevealMenuItem"
            text: qsTr("Bring to front")
            enabled: dockSpace.canBringPanelToFront(panelMenu.panelId)
            onTriggered: dockSpace.bringPanelToFront(panelMenu.panelId)
        }
        readonly property Component shownAction: ThemedMenuItem {
            objectName: "panelShownMenuItem"
            text: qsTr("Open")
            showMark: true
            marked: panelMenu.open
            onTriggered: dockSpace.setOpen(panelMenu.panelId, !panelMenu.open)
        }
        readonly property Component headerAction: ThemedMenuItem {
            objectName: "panelHeaderMenuItem"
            text: qsTr("Header")
            showMark: true
            marked: dockSpace.layout.hiddenHeaders.indexOf(panelMenu.panelId) < 0
            onTriggered: dockSpace.setHeaderShown(panelMenu.panelId, !marked)
        }
        readonly property Component floatingAction: ThemedMenuItem {
            objectName: "panelFloatingMenuItem"
            text: qsTr("Floating")
            showMark: true
            enabled: panelMenu.open
            marked: panelMenu.floating
            onTriggered: dockSpace.toggleFloating(panelMenu.group)
        }
        readonly property Component collapsedAction: ThemedMenuItem {
            objectName: "panelCollapsedMenuItem"
            text: qsTr("Collapsed")
            showMark: true
            enabled: panelMenu.floating
            marked: panelMenu.floating && dockSpace.layout.isCollapsed(panelMenu.group)
            onTriggered: dockSpace.setCollapsed(panelMenu.group, !marked)
        }
    }

    component LookSlider: RowLayout {
        property alias text: label.text
        property alias from: slider.from
        property alias to: slider.to
        property alias value: slider.value
        signal moved(real value)
        Layout.fillWidth: true
        spacing: 10
        Label {
            id: label
            Layout.preferredWidth: 90
            color: enabled ? AppTheme.text : AppTheme.disabledText
        }
        ThemedSlider {
            id: slider
            Layout.fillWidth: true
            onMoved: parent.moved(value)
        }
    }

    // The glass look, as a settings dialog in the middle of the window; it
    // does not darken the window, so changes show as they are made.
    // The gamepad's buttons run the race's actions while the window has the focus (Preferences takes them while it
    // changes a binding).
    Connections {
        target: window.viewer.gamepad
        function onButtonChanged(button, pressed) {
            if (preferencesDialog.visible || (pressed && (!window.active || !Preferences.viewerVisible)))
                return
            raceControls.handlePad(button, pressed)
        }
    }

    RaceControls {
        id: raceControls
        objectName: "raceControls"
        viewer: window.viewer
        keyWindow: window
        commandKeysEnabled: window.canOpenCommands && window.active && !localPalette.visible
        voiceKeyEnabled: localVoiceBar.visible && localVoiceBar.available
        onTalkKey: pressed => { if (pressed) localVoiceBar.pressMic(); else localVoiceBar.releaseMic() }
        onCancelTalkKey: if (localVoiceBar.voice?.listening) localVoiceBar.cancel()
        onCommandFieldRequested: localPalette.open()
        onGoToRequested: goToPopup.open()
    }

    // Intent dispatch stays inside this window: the local palette does
    // not enable MCP or require an external process or network connection.
    readonly property bool canOpenCommands: localControl !== null && !setupsEditing
        && !openingFile && !preferencesDialog.visible && !(shutdown && shutdown.closing)
    LocalCommandPalette {
        id: localPalette
        parent: Overlay.overlay
        backend: window.localControl
        configuredVoiceVersion: window.voiceModules?.activeVersion || ""
        onPresentTypedGuide: handoff => localVoiceBar.presentTyped(handoff)
        onTypedWarm: (ticket,waiting) => localVoiceBar.showModuleWait(ticket,waiting,true)
        summaryText: value => localVoiceBar.concise(value)
        history: editHistory
        session: window.session
        onDismissCue: actionTrail.clear()
    }

    LocalVoiceControl {
        id: localVoiceBar
        parent: tabStrip.commandSlot
        anchors.fill: parent
        voice: window.localVoice
        configuredVoiceVersion: window.voiceModules?.activeVersion || ""
        backend: window.localControl
        history: editHistory
        session: window.session
        available: window.canOpenCommands && window.active && !localPalette.visible
        voiceKeyLabel: { raceControls.revision; return raceControls.keyText("voiceTalk") }
        commandKeyLabel: { raceControls.revision; return raceControls.keyText("commandPalette") }
        cueMode: localPalette.cueMode
        onCue: (outcome, origin) => window.beginVoicePath(outcome, origin)
        onEarlyCue: (outcome, origin) => window.offerVoicePlan(outcome, origin)
        onDismissCue: window.clearVoicePresentation()
        onConfigurePreferences: { preferencesDialog.section=6; preferencesDialog.open() }
        onInspect: (outcome, text, ticket) => localPalette.inspectVoice(outcome, text, ticket)
    }

    // Native voice paths describe controls and use their ordinary handlers.
    // They never dispatch a controller edit and then draw a fake click.
    function voiceAnchor(kind, row, anchor, arrive) {
        return {kind, row, anchor, arrive}
    }
    function voicePanel(panel, steps) {
        if (!panel)
            return true
        if (!dockSpace.canUsePanel(panel)) {
            // If a dock is simply closed, show it using its native action.
            // Never undo Hide All, drag, split or maximize behind the user.
            if(!dockSpace.ready || dockSpace.hideAll || dockSpace.dragFrame || dockSpace.splitting ||
               dockSpace.maximizedPanel || !dockSpace.panel(panel)?.available || dockSpace.isOpen(panel))return false
            const open=voiceAnchor("open-panel:"+panel,0,() => window.menuAnchor(viewMenu),
                () => { dockSpace.setOpen(panel,true); return dockSpace.canUsePanel(panel) })
            open.skip=() => dockSpace.canUsePanel(panel)
            steps.push(open)
        }
        const step = voiceAnchor("panel:" + panel, 0,
                        () => dockSpace.panelTabItem(panel), () => dockSpace.selectShownPanel(panel))
        step.skip = () => dockSpace.showingPanel(panel)
        step.opening = () => dockSpace.animating
        steps.push(step)
        return true
    }
    function clearVoicePasses() {
        passTools.selector.closeGuidedOption()
        modifierComposition.clearPendingFlags()
    }
    function revealVoiceItem(scroll, item) {
        const flick = scroll?.contentItem
        if (!flick || !item || !flick.contentItem)
            return false
        const destination = item.mapToItem(flick.contentItem, 0, 0)
        flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, destination.y - 20))
        return true
    }
    function clearVoicePlan() {
        window.clearVoicePasses()
        voiceTarget.pendingVoiceId = ""
        voiceConditions.pendingVoiceLine = ""
        voiceSearchDevices.pendingVoiceCpu = false
        voiceAlgorithm.pendingVoiceId = ""
    }
    function addVoicePlan(outcome, steps) {
        const data = outcome.data
        const ticket = outcome.ticket
        const committingPlan = outcome.status === "prepared"
        const windows = [], target = [], conditions = [], setup = []
        if (data.seek_needed) {
            if (!voicePanel("inputs", steps)) return false
            steps.push(voiceAnchor("early-checkpoint", 0, () => raceTimeline,
                                   () => localControl.visitCheckpoint(ticket)))
        }
        if (data.passes.length > 0) {
            for (const row of data.passes) {
                const index = row.number - 1
                windows.push(voiceAnchor("open-pass-dropdown", row.number,
                    () => passTools.selector.indicator,
                    () => passTools.selector.openGuidedOption(index)))
                windows.push(voiceAnchor("select-pass", row.number,
                    () => passTools.selector.guidedOptionItem(index),
                    () => passTools.selector.activateGuidedOption(index)))
                windows.push(voiceAnchor("pass-window-start", row.number,
                    () => modifierComposition.voiceWindowControl(index, row.id, false),
                    () => modifierComposition.stageVoiceWindow(index, row.id, {minTimeMs: String(data.min_ms)})))
                windows.push(voiceAnchor("pass-window-end", row.number,
                    () => modifierComposition.voiceWindowControl(index, row.id, true),
                    () => {
                        const value = localControl.visitGuidedPass(ticket, row.number, row.id)
                        return value.status === "staged" && modifierComposition.stageVoiceWindow(index, row.id,
                            {maxTimeMs: String(data.checkpoint_ms), maxTimeMode: "fixed"})
                    }))
            }
        }
        if (data.stage_target) target.push(voiceAnchor("plan-target", 0, () => voiceTarget.voiceTarget("velocity"),
            () => { voiceTarget.pendingVoiceId = "velocity"; return true }))
        if (data.condition) {
            conditions.push(voiceAnchor("reveal-condition", 0, () => conditionsScroll,
                () => window.revealVoiceItem(conditionsScroll, voiceConditions.voiceConditionEditor)))
            conditions.push(voiceAnchor("plan-condition", 0, () => voiceConditions.voiceConditionEditor,
                () => { voiceConditions.pendingVoiceLine = data.condition; return true }))
        }
        if (data.choose_cpu || data.choose_algorithm) {
            if (data.choose_cpu) {
                setup.push(voiceAnchor("reveal-device", 0, () => searchScroll,
                    () => window.revealVoiceItem(searchScroll, voiceSearchDevices.voiceCpuRow())))
                setup.push(voiceAnchor("plan-device", 0, () => voiceSearchDevices.voiceCpuRow(),
                    () => { voiceSearchDevices.pendingVoiceCpu = true; return true }))
            }
            if (data.choose_algorithm) {
                const algorithm = "basic-brute-force"
                // Simplified view uses real strategy tiles rather than a hidden combo.
                const tile = () => voiceAlgorithm.voiceTarget(algorithm)
                setup.push(voiceAnchor("reveal-algorithm", 0, () => searchScroll,
                    () => window.revealVoiceItem(searchScroll, tile())))
                setup.push(voiceAnchor("select-algorithm", 0, tile, () => {
                    if (!tile()?.enabled || !tile()?.visible) return false
                    voiceAlgorithm.pendingVoiceId = algorithm
                    return true
                }))
            }
        }
        if (!appendVoicePlanPanel("passes", windows, steps) ||
            !appendVoicePlanPanel("target", target, steps) ||
            !appendVoicePlanPanel("conditions", conditions, steps) ||
            !appendVoicePlanPanel("search", setup, steps))
            return false
        if (committingPlan) {
            if (!voicePanel("searchControls", steps)) return false
            steps.push(voiceAnchor("plan-start", 0, () => searchStartControl, () => true))
        }
        // Only actual arrivals count. Navigation may have to be resolved
        // again when switching panels; a moved semantic anchor is live.
        for (const step of steps) {
            if (step.kind.startsWith("panel:")) continue
            const key = window.voicePlanKey(step)
            const arrive = step.arrive
            step.skip = () => !!window.voicePlanSeen[key]
            step.arrive = () => {
                if (arrive() === false) return false
                window.voicePlanSeen[key] = true
                return true
            }
        }
        return true
    }

    property string voicePlanTicket: ""
    property var voicePlanSeen: ({})
    property var voicePlanOffer: null
    property Item voicePlanOrigin: null
    function voicePlanKey(step) { return step.kind + "#" + step.row }
    function appendVoicePlanPanel(panel, group, steps) {
        const fresh = group.filter(step => !window.voicePlanSeen[voicePlanKey(step)])
        if (!fresh.length) return true
        if (!voicePanel(panel, steps)) return false
        for (const step of fresh) steps.push(step)
        return true
    }
    property bool voiceGuideMenuOwned: false
    property bool voiceComparisonMenuOwned: false
    // A menu's heading in the menu bar: the cue for commands whose control is in that menu.
    function menuAnchor(menu) {
        for (let i=0; i<menuBar.count; ++i)
            if (menuBar.menuAt(i) === menu)
                return menuBar.itemAt(i)
        return null
    }
    function fileMenuAnchor() { return menuAnchor(fileMenu) }
    // Checked local requests carried out with the controls' own code.
    Connections {
        target: window.localControl
        function onUiAction(id, data) {
            if (id === "viewer.camera") {
                window.stopFollowing()
                viewport.focusCurrentCar()
            } else if (id === "replay.open_picker" && window.canOpenMap) {
                window.openMapOrReplay()
            } else if (id === "replay.compare_picker") {
                window.pickComparisonReplay()
            } else if (id === "settings.packs_picker") {
                packsDialog.open()
            } else if (id === "settings.results_picker") {
                Preferences.browseForResultsFolder()
            } else if (id === "app.show_panel") {
                // As the View menu does: open it if closed, then bring it to the front.
                const known = !!dockSpace.panel(data.panel) && dockSpace.panel(data.panel).available
                if (known && !dockSpace.hideAll && !dockSpace.isOpen(data.panel)) dockSpace.setOpen(data.panel, true)
                window.localControl.reportUiAction(known && dockSpace.selectShownPanel(data.panel))
            } else if (id === "app.hide_panel") {
                const open = dockSpace.isOpen(data.panel)
                if (open) dockSpace.closePanel(data.panel)
                window.localControl.reportUiAction(open && !dockSpace.isOpen(data.panel))
            } else if (id === "app.hide_all_panels") {
                dockSpace.hideAll = data.hide
                window.localControl.reportUiAction(dockSpace.hideAll === data.hide)
            } else if (id === "history.select") {
                if (data.group) {
                    historyPanel.openSearch(data.row)
                    window.localControl.reportUiAction(historyPanel.history.search === data.key)
                } else {
                    historyPanel.choose(data.row, true)
                    window.localControl.reportUiAction(historyPanel.voiceResultKey === data.key)
                }
            } else if (id === "settings.cue_mode") {
                localPalette.cueMode = data.mode
                window.localControl.reportUiAction(localPalette.cueMode === data.mode)
            } else if (id === "results.video_export") {
                const available = videoExportDialog.exporter.available
                if (available) videoExportDialog.open()
                window.localControl.reportUiAction(available)
            } else if (id === "app.reset_layout") {
                dockSpace.resetLayout()
                window.localControl.reportUiAction(true)
            }
        }
    }
    function guideHelpAnchor() {
        for (let i=0; i<menuBar.count; ++i)
            if (menuBar.menuAt(i) === helpMenu)
                return menuBar.itemAt(i)
        return null
    }
    function openVoiceGuideMenu() {
        const heading=guideHelpAnchor()
        if (!heading || helpMenu.visible)
            return false
        voiceGuideMenuOwned=true
        helpMenu.popup(heading,0,heading.height)
        return true
    }
    function closeVoiceGuideMenu() {
        if (voiceGuideMenuOwned)
            helpMenu.close()
        if (voiceComparisonMenuOwned)
            fileMenu.close()
    }
    function clearVoicePresentation() {
        const wasPlan = !!voicePlanTicket
        voicePlanTicket = ""
        voicePlanSeen = ({})
        voicePlanOffer = null
        voicePlanOrigin = null
        actionTrail.clear(wasPlan)
        historyPanel.closeVoiceResultMenu()
        closeVoiceGuideMenu()
        if (wasPlan) window.clearVoicePlan()
    }
    function abortVoicePlan(ticket) {
        if (ticket !== voicePlanTicket) return
        window.clearVoicePresentation()
        if (localVoiceBar.prepared === ticket) {
            localVoiceBar.dropGuide(ticket, qsTr("Target changed"))
        } else {
            // Missing/moved controls must not leave a draft that could
            // disappear and silently start a search on final release.
            localVoiceBar.cancel()
        }
    }
    function offerVoicePlan(outcome, origin) {
        const ticket = outcome.ticket || ""
        if (!ticket) return
        if (ticket !== voicePlanTicket || outcome.data?.reset_preview)
            window.clearVoicePresentation()
        voicePlanTicket = ticket
        voicePlanOrigin = origin
        voicePlanOffer = outcome
        if (!actionTrail.active || actionTrail.action !== "search.compose")
            window.advanceVoicePlan()
    }
    function advanceVoicePlan() {
        const outcome = voicePlanOffer
        const ticket = voicePlanTicket
        if (!outcome || !ticket || actionTrail.active) return
        voicePlanOffer = null
        const committingPlan = outcome.status === "prepared"
        const steps = []
        const fail = () => window.abortVoicePlan(ticket)
        if (!window.addVoicePlan(outcome, steps)) { fail(); return }
        if (!steps.length) return
        const current = () => window.canOpenCommands && window.active && ticket === window.voicePlanTicket &&
            (committingPlan ? localControl.guidedCurrent(ticket) : localControl.previewCurrent(ticket))
        const done = () => {
            if (ticket !== window.voicePlanTicket) return
            if (!committingPlan) { window.advanceVoicePlan(); return }
            actionTrail.aboutToAct("native-commit", 0, actionTrail.lastActionFrame)
            actionTrail.applying = true
            const result = localVoiceBar.completeGuide(ticket)
            modifierComposition.synchronizePassModel()
            window.clearVoicePlan()
            voicePlanTicket = ""
            voicePlanSeen = ({})
            voicePlanOffer = null
            voicePlanOrigin = null
            actionTrail.applying = false
            actionTrail.phase = result.status
            if (result.status === "accepted")
                actionTrail.observed("native-commit", 0, actionTrail.lastActionFrame)
        }
        if (!actionTrail.follow("search.compose", steps, voicePlanOrigin, current, done, fail))
            fail()
    }
    Timer {
        interval: 120
        repeat: true
        running: !!window.voicePlanTicket
        onTriggered: {
            const ticket = window.voicePlanTicket
            if (!actionTrail.applying && !(localVoiceBar.prepared === ticket
                ? localControl.guidedCurrent(ticket) : localControl.previewCurrent(ticket)))
                window.abortVoicePlan(ticket)
        }
    }

    function voiceBuildOnBestControl(strategy, expected) {
        const settings = voiceAlgorithm.settingsItem
        if (!settings || settings.controller !== window.controller ||
                strategy !== "basic-brute-force" || voiceAlgorithm.selectedId !== strategy)
            return null
        const control = settings.voiceBuildOnBestControl
        return control && control.enabled && control.checked === expected ? control : null
    }

    // Resolve live semantic settings rather than stale coordinates or an
    // index into the current form: the form is rebuilt when its owner changes.
    function findVoiceChild(root,accept) {
        if(!root)return null
        if(accept(root))return root
        for(const child of root.children || []) {
            const found=findVoiceChild(child,accept)
            if(found)return found
        }
        return null
    }
    function voiceOptionControl(data) {
        const root=data.number>0?modifierComposition.voiceSettingsItem(data.number-1,data.ownerId):
                   data.number<0?voiceTarget.settingsItem:voiceAlgorithm.settingsItem
        const found=findVoiceChild(root,i => i.helpId && (i.helpId===data.ownerId+"."+data.fieldKey ||
            i.helpId.endsWith("."+data.fieldKey)))
        return found ? (found.voiceControl || found) : null
    }
    function addFoldVisits(steps,resolve,scroll) {
        // Re-evaluate the ancestor chain on arrival, after the real pass or
        // panel has been selected. Open outer folds first, before their children.
        const first=() => {
            let outer=null
            for(let item=resolve();item;item=item.parent)if(item.voiceHeading && !item.open)outer=item
            return outer
        }
        for(let i=0;i<4;i++){
            const expose=voiceAnchor("reveal-setting-fold",0,() => scroll,() => window.revealVoiceItem(scroll,first()?.voiceHeading))
            expose.skip=() => !first() || actionTrail.liveRect(first().voiceHeading).width>0
            steps.push(expose)
            const unfold=voiceAnchor("open-setting-fold",0,() => first()?.voiceHeading,() => {const f=first();if(!f)return false;f.open=true;return true})
            unfold.skip=() => !first()
            steps.push(unfold)
        }
    }
    function voiceRoute(key, data) {
        const paths = {
                "viewer.speed": ["playback", () => playbackRate],
                "viewer.faster": ["playback", () => playbackRate],
                "viewer.slower": ["playback", () => playbackRate],
                "viewer.play": ["playback", () => playPauseButton],
                "viewer.pause": ["playback", () => playPauseButton],
                "viewer.seek": ["inputs", () => raceTimeline],
                "viewer.step": ["inputs", () => raceTimeline],
                "tabs.next": ["", () => tabStrip.tabItem(data.target)],
                "tabs.previous": ["", () => tabStrip.tabItem(data.target)],
                "tabs.focus": ["", () => tabStrip.tabItem(data.target)],
                "search.start": ["searchControls", () => searchStartControl],
                "search.horizon": ["search", () => horizonField],
                "tas.add_input": ["base", () => baseInputScriptScroll],
                "tas.delete_inputs_after": ["base", () => baseInputScriptScroll],
                "tas.undo_base": ["base", () => baseInputScriptScroll],
                "tas.keep_best": ["results", () => searchInputs.voiceKeepControl],
                "search.evaluate_base": ["results", () => evaluateBaseControl],
                "search.set_strategy": ["search", () => voiceAlgorithm.voiceTarget(data.id)],
                "search.set_target": ["target", () => voiceTarget.voiceTarget(data.id)],
                "search.use_cpu": ["search", () => voiceSearchDevices.voiceCpuRow()],
                "passes.set_one": ["passes", () => passTools.selector.indicator],
                "passes.remove": ["passes", () => passTools.selector.indicator],
                "passes.move": ["passes", () => passTools.selector.indicator],
                "passes.add": ["passes", () => passTools.addControl],
                "settings.cpu_workers": ["search", () => voiceSearchDevices.voiceCpuDetail(true)],
                "viewer.select_run": ["race", () => runSelector],
                "notifications.existing_job": ["results", () => voiceAttempts],
                "notifications.cancel_existing": ["results", () => voiceAttempts],
                "results.export": ["results", () => searchInputs.voiceCopyControl],
                "results.undo_export": ["results", () => searchInputs.voiceCopyControl],
                "results.copy_best": ["results", () => searchInputs.voiceCopyControl],
                "search.restart_every": ["search", () => window.findVoiceChild(restartControls,i => i.objectName==="autoRestartTimeCheckBox")],
                "search.restarts_off": ["search", () => restartControls],
                "search.cancel_evaluation": ["results", () => evaluateBaseControl],
                "tas.delete_inputs_between": ["base", () => baseInputScriptScroll],
                "tas.delete_inputs_at": ["base", () => baseInputScriptScroll],
                "tas.change_input": ["base", () => baseInputScriptScroll],
                "search.set_option": [data.number>0?"passes":data.number<0?"target":"search", () => window.voiceOptionControl(data)],
                "viewer.camera": ["race", () => [null, farCameraControl, nearCameraControl, internalCameraControl][data.preset] || null],
                "replay.open_picker": ["", () => window.fileMenuAnchor()],
                "replay.compare_picker": ["", () => window.fileMenuAnchor()],
                "replay.remove_comparison": ["", () => window.fileMenuAnchor()],
                "settings.packs_picker": ["", () => window.fileMenuAnchor()],
                "settings.results_picker": ["", () => window.menuAnchor(editMenu)],
                "setups.use": ["", () => window.menuAnchor(editMenu)],
                "setups.save": ["", () => window.menuAnchor(editMenu)],
                "history.use_setup": ["history", () => historyPanel.voiceOpenResultControl],
                "viewer.drive_start": ["race", () => runSelector],
                "viewer.drive_stop": ["race", () => runSelector],
                "settings.improvement_sound": ["", () => window.menuAnchor(editMenu)],
                "tas.shift_inputs_after": ["base", () => baseInputScriptScroll],
                "analysis.debug_start": ["inputs", () => raceTimeline],
                "tabs.new": ["", () => tabStrip],
                "tabs.duplicate": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tabs.close": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "results.copy_run_code": ["results", () => searchInputs.voiceRunCodeControl],
                "setups.copy_code": ["", () => window.menuAnchor(editMenu)],
                "tas.branch_here": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tas.new_from_start": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tas.save_setup": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tabs.rename": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tas.rename": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "tabs.focus_name": ["", () => tabStrip.tabItem(data.target)],
                "passes.duplicate": ["passes", () => passTools.selector.indicator],
                "passes.reset": ["passes", () => passTools.selector.indicator],
                "app.show_panel": ["", () => window.menuAnchor(viewMenu)],
                "app.hide_panel": ["", () => window.menuAnchor(viewMenu)],
                "app.hide_all_panels": ["", () => window.menuAnchor(viewMenu)],
                "app.reset_layout": ["", () => window.menuAnchor(viewMenu)],
                "tas.open": ["", () => tabStrip],
                "results.video_export": ["", () => window.fileMenuAnchor()],
                "settings.cue_mode": ["", () => window.menuAnchor(editMenu)],
                "history.select": ["history", () => historyPanel.voiceHistoryTable],
                "search.restart_after_attempts": ["search", () => window.findVoiceChild(restartControls,i => i.objectName==="autoRestartAttemptsCheckBox")],
                "search.restart_on_stall": ["search", () => window.findVoiceChild(restartControls,i => i.objectName==="autoRestartStallCheckBox")],
                "passes.set_range": ["passes", () => passTools.selector.indicator],
                "history.keep_selected": ["history", () => historyPanel.voiceOpenResultControl],
                "history.share_run": ["history", () => historyPanel.voiceOpenResultControl],
                "history.copy_inputs": ["history", () => historyPanel.voiceOpenResultControl],
                "search.clear_condition": ["conditions", () => voiceConditions.voiceConditionEditor],
                "search.randomize_seeds": ["search", () => randomSeedsControl],
                "search.set_backend": ["search", () => (data.argument === "cuda" || data.argument === "hip")
                    ? voiceSearchDevices.voiceDeviceRow(data.argument) : voiceSearchDevices.voiceCpuDetail(false)],
                "analysis.debug_stop": ["inputs", () => raceTimeline],
                "analysis.preview_attempts": ["results", () => previewAttemptsControl],
                "history.open_copy": ["history", () => historyPanel.voiceOpenResultControl],
                "guide.open_first": ["", () => voiceGuideMenuOwned && helpMenu.opened && guideMenuItem.enabled ? guideMenuItem : null],
                "app.help": ["", () => window.guideHelpAnchor()],
                "app.available": ["", () => window.guideHelpAnchor()],
                "app.examples_about": ["", () => window.guideHelpAnchor()],
                "app.explain": ["", () => window.guideHelpAnchor()],
                "app.status": ["", () => tabStrip.tabItem(window.tabs.currentIndex)],
                "app.undo_voice_edit": ["", () => window.menuAnchor(editMenu)],
                "app.redo_voice_edit": ["", () => window.menuAnchor(editMenu)],
                "search.stop": ["searchControls", () => searchStopControl],
                "search.status": ["results", () => voiceAttempts],
                "search.current_best": ["results", () => searchInputs],
                "search.base_score": ["results", () => evaluateBaseControl],
                "search.strategy_settings": ["search", () => voiceAlgorithm.settingsItem || voiceAlgorithm],
                "search.condition": ["conditions", () => voiceConditions.voiceConditionEditor],
                "search.list_options": [data.argument==="target"?"target":"search", () => data.argument==="target"?voiceTarget:voiceAlgorithm],
                "search.setup_summary": ["search", () => voiceAlgorithm],
                "search.restart_on_goal": ["search", () => window.findVoiceChild(restartControls,i => i.objectName==="autoRestartGoalCheckBox")],
                "history.list": ["history", () => historyPanel.voiceHistoryTable],
                "history.compare_first_pickup": ["history", () => historyPanel.voiceResultRow() || historyPanel.voiceHistoryTable],
                "viewer.clock": ["inputs", () => raceTimeline],
                "viewer.back": ["inputs", () => raceTimeline],
                "viewer.rewind": ["inputs", () => raceTimeline],
                "viewer.input_jump": ["inputs", () => raceTimeline],
                "viewer.telemetry": ["telemetry", () => telemetryPanel],
                "viewer.trajectory": ["race", () => viewport],
                "map.checkpoints": ["splits", () => checkpointSplitOverlay],
                "map.nearest_checkpoint": ["race", () => viewport],
                "map.whiteboard": ["race", () => viewport],
                "map.drawings_visible": ["race", () => viewport],
                "map.inspect_layout": ["race", () => viewport],
                "analysis.compare_lines": ["race", () => viewport],
                "analysis.attempt_preview": ["results", () => previewAttemptsControl],
                "passes.list": ["passes", () => passTools.selector],
                "passes.list_all": ["passes", () => passTools.selector],
                "passes.describe": ["passes", () => passTools.selector],
                "tabs.list": ["", () => tabStrip],
                "tas.list": ["tases", () => tasesDockPanel],
                "tas.inputs": ["base", () => baseInputScriptScroll],
                "tas.inputs_between": ["base", () => baseInputScriptScroll],
                "setups.list": ["", () => window.menuAnchor(editMenu)],
                "settings.toggle": ["", () => window.menuAnchor(editMenu)],
                "settings.time_unit": ["", () => window.menuAnchor(editMenu)],
                "results.folder": ["", () => window.menuAnchor(editMenu)],
                "target": ["target", () => voiceTarget.voiceTarget("volume-entry-time")],
                "box_place": ["race", () => viewport],
                "gpu_basic_v1": ["search", () => voiceAlgorithm.voiceTarget("basic-brute-force")],
                "basic_start_v1": ["search", () => voiceAlgorithm.voiceTarget("basic-brute-force")],
                "distance_to_finish_configure_v1": ["target", () => voiceTarget.voiceTarget("distance-target")],
                "box_size": ["race", () => viewport],
                "condition": ["conditions", () => voiceConditions.voiceConditionEditor],
                "anti_trigger_v1": ["conditions", () => voiceAntiTriggers.voiceAddControl],
                "last_improvement_condition_v1": ["conditions", () => voiceConditions.voiceConditionEditor],
                "checkpoint_collision_distance_v1": ["conditions", () => voiceConditions.voiceConditionEditor],
                "race_goal_v1": ["target", () => voiceTarget.voiceTarget(data.race_goal)],
                "trigger_weight_v1": ["target", () => voiceTarget.builtInTargetTileOf("Entry time + speed")],
                "search_controls_panel_v1": ["", () => window.menuAnchor(viewMenu)],
                "point_place_v1": ["target", () => voiceTarget.voiceTarget("point-target")],
                "target_translate_v1": ["race", () => viewport],
                "target_radial_v1": ["race", () => viewport],
                "target_resize_v1": ["race", () => viewport]
        }
        return paths[key] || null
    }
    function appendPassSelection(steps,row){
        const index=row.number-1
        steps.push(voiceAnchor("open-pass-dropdown",row.number,() => passTools.selector.indicator,
                    () => passTools.selector.openGuidedOption(index)))
        steps.push(voiceAnchor("select-pass",row.number,() => passTools.selector.guidedOptionItem(index),
                    () => passTools.selector.activateGuidedOption(index)))
    }
    function addCommandPassRoute(key,data,steps){
        if(!voicePanel("passes",steps))return false
        for(const row of data.rowVisits){
            appendPassSelection(steps,row)
            const target=() => {
                if(key==="search.set_option")return window.voiceOptionControl(data)
                if(key==="passes.set_one" || key==="passes.set_range")
                    return modifierComposition.enabledControl(row.number-1,row.id,row.enabled)
                if(key==="passes.remove")return passTools.removeControl
                if(key==="passes.move")return Number(data.argument)>row.number?passTools.downControl:passTools.upControl
                return passTools.selector
            }
            if(key==="search.set_option"){
                addFoldVisits(steps,target,passesScroll)
                const reveal=voiceAnchor("reveal-pass-setting",row.number,() => passesScroll,() => window.revealVoiceItem(passesScroll,target()))
                reveal.skip=() => actionTrail.liveRect(target()).width>0
                steps.push(reveal)
            }
            steps.push(voiceAnchor("pass:"+key,row.number,target,() => true))
        }
        return true
    }
    function addFeatureFieldVisit(steps, field, scroll, row, resolve) {
        addFoldVisits(steps,resolve,scroll)
        const reveal=voiceAnchor("reveal-feature:" + field,row,() => scroll,
                    () => window.revealVoiceItem(scroll,resolve()))
        reveal.skip=() => actionTrail.liveRect(resolve()).width>0
        steps.push(reveal)
        steps.push(voiceAnchor("feature:" + field,row,resolve,() => true))
    }
    function addProgramRoute(step, steps){
        const key=step.key
        if (key === "steering_hold_v1") {
            if (!voicePanel("passes",steps)) return false
            const number=Number(step.pass_number)
            if (!Number.isInteger(number) || number<1) return false
            appendPassSelection(steps,{number:number})
            const fields=key === "steering_hold_v1" ? step.feature_fields : ["steerMode"]
            for (const field of fields || [])
                addFeatureFieldVisit(steps,field,passesScroll,number,() =>
                    window.voiceOptionControl({number:number,ownerId:"input-insertion",fieldKey:field}))
            return !!fields && fields.length>0
        }
        if (key === "velocity_hold_v1" || key === "pose_secondary_v1") {
            if (!voicePanel("target",steps)) return false
            const owner=key === "velocity_hold_v1" ? "velocity" : "pose-target"
            // When the secondary UI is still off, visit its real enable
            // control; the atomic edit reveals the next field.
            const field=key === "velocity_hold_v1" ? step.feature_field : "secondaryEnabled"
            addFeatureFieldVisit(steps,field,targetScroll,0,() =>
                window.voiceOptionControl({number:-1,ownerId:owner,fieldKey:field}))
            return true
        }
        if (key === "comparison_inputs_v1") {
            // The source is already selected/retained; never open a file picker
            // or manufacture pointer clicks while the native comparison is staged.
            steps.push(voiceAnchor("comparison:menu",0,() => window.fileMenuAnchor(),() => {
                const heading=window.fileMenuAnchor()
                if (!heading || fileMenu.visible) return false
                window.voiceComparisonMenuOwned=true
                fileMenu.popup(heading,0,heading.height)
                return true
            }))
            steps.push(voiceAnchor("comparison:inputs",0,() =>
                window.voiceComparisonMenuOwned && fileMenu.opened && compareInputsMenuItem.enabled ? compareInputsMenuItem : null,
                () => { if (!window.voiceComparisonMenuOwned) return false; fileMenu.close(); return true }))
            return true
        }
        if (key === "ingame_wireframe_v1" || key === "simplified_real_car_v1") {
            if (!voicePanel("graphics", steps)) return false
            steps.push(voiceAnchor("feature:" + key, 0, () => {
                const control = key === "ingame_wireframe_v1" ? graphicsInspector.voiceInGameWireframeControl
                                                              : graphicsInspector.voiceSimplifiedRealCarControl
                return control.visible && control.enabled ? control : null
            }, () => true))
            return true
        }
        if (key === "trajectory_tail_v1" || key === "comparison_offset_v1") {
            if (!voicePanel("graphics",steps)) return false
            const index=key === "comparison_offset_v1" ? 0 : 1
            const tab=voiceAnchor("graphics-tab",0,() => graphicsInspector.voiceTab(index),
                                  () => graphicsInspector.selectVoiceTab(index))
            tab.skip=() => graphicsInspector.currentTab===index
            steps.push(tab)
            steps.push(voiceAnchor("feature:" + key,0,() => {
                const control=index===0 ? graphicsInspector.voiceOffsetControl : graphicsInspector.voiceTailControl
                return control.voiceControl || control
            },() => true))
            return true
        }
        if(step.rowVisits && step.rowVisits.length)return addCommandPassRoute(key,step,steps)
        if(key==="window"){
            if(!voicePanel("passes",steps))return false
            for(const row of step.passes || []){
                appendPassSelection(steps,row)
                const index=row.number-1
                const values={minTimeMs:String(step.min_ms),maxTimeMs:String(step.max_ms),maxTimeMode:"fixed"}
                steps.push(voiceAnchor("program-window-start",row.number,() => modifierComposition.voiceWindowControl(index,row.id,false),() => true))
                steps.push(voiceAnchor("program-window-end",row.number,() => modifierComposition.voiceWindowControl(index,row.id,true),
                    () => modifierComposition.stageVoiceWindow(index,row.id,values)))
            }
            // No changed enabled rows: the pass selector explains this no-op.
            if(!(step.passes || []).length)steps.push(voiceAnchor("program-pass-state",0,() => passTools.selector,() => true))
            return true
        }
        if (key === "distance_to_finish_configure_v1" && step.basic &&
                !addProgramRoute({key: "basic_start_v1"}, steps)) return false
        const route=voiceRoute(key,step)
        if(!route || !voicePanel(route[0],steps))return false
        if (key === "gpu_basic_v1") {
            const device = () => voiceSearchDevices.voiceDeviceRow(step.backend)
            const reveal = voiceAnchor("reveal:gpu",0,() => searchScroll,() => window.revealVoiceItem(searchScroll,device()))
            reveal.skip = () => actionTrail.liveRect(device()).width > 0
            steps.push(reveal)
            steps.push(voiceAnchor("program:gpu",0,device,() => true))
        }
        const scroll=route[0]==="target"?targetScroll:route[0]==="conditions"?conditionsScroll:route[0]==="search"?searchScroll:route[0]==="results"?resultsScroll:null
        if(scroll){
            const r=voiceAnchor("reveal:"+key,0,() => scroll,() => window.revealVoiceItem(scroll,route[1]()))
            r.skip=() => actionTrail.liveRect(route[1]()).width>0
            steps.push(r)
        }
        steps.push(voiceAnchor("program:"+key,0,route[1],() => true))
        return true
    }
    function beginVoicePath(outcome, origin) {
        const reviewing = outcome.status === "review"
        const key = outcome.command
        const ticket = outcome.ticket || ""
        const data = outcome.data || {}
        if (!reviewing && outcome.status !== "prepared")
            return
        const steps = []
        const fail = function() {
            if (key === "search.compose") window.clearVoicePlan()
            else window.clearVoicePasses()
            if (key === "history.open_copy") historyPanel.closeVoiceResultMenu()
            if (key === "guide.open_first") window.closeVoiceGuideMenu()
            if (reviewing) localVoiceBar.showReview(ticket)
            else localVoiceBar.dropGuide(ticket, qsTr("No visible control"))
        }
        const byPass = key === "passes.enable" || key === "passes.disable" || key === "passes.undo"
        const byWindow = key === "passes.set_window" || (key === "passes.undo" && data.restore_windows)
        if (key === "search.compose") {
            window.offerVoicePlan(outcome, origin)
            return
        }
        if (key === "voice.program") {
            for(const step of data.steps || []) if(!addProgramRoute(step,steps)){fail();return}
            if(!steps.length){fail();return}
        } else if (data.rowVisits && data.rowVisits.length) {
            if(!addCommandPassRoute(key,data,steps)){fail();return}
        } else if (key === "viewer.seek" && data.followup_play) {
            if (!voicePanel("inputs", steps)) { fail(); return }
            steps.push(voiceAnchor("replay-sequence-seek",0,() => raceTimeline,
                () => localControl.visitGuidedReplaySequence(ticket,false)))
            if (!voicePanel("playback",steps)) { fail(); return }
            steps.push(voiceAnchor("replay-sequence-play",0,() => playPauseButton,
                () => localControl.visitGuidedReplaySequence(ticket,true)))
        } else if (key === "search.set_build_on_best") {
            if (!voicePanel("search", steps)) { fail(); return }
            const control = () => window.voiceBuildOnBestControl(data.strategy, data.before)
            const reveal = voiceAnchor("reveal-build-on-best", 0, () => searchScroll,
                () => window.revealVoiceItem(searchScroll, control()))
            reveal.skip = () => actionTrail.liveRect(control()).width > 0
            steps.push(reveal)
            steps.push(voiceAnchor("stage-build-on-best", 0, control,
                () => localControl.visitGuidedBuildOnBest(ticket, data.strategy, data.before)))
        } else if (byWindow) {
            if ((data.passes || []).length && !voicePanel("passes", steps)) { fail(); return }
            for (const row of data.passes || []) {
                const index = row.number - 1
                const windowValues = data.restore_windows ? row.window : {
                    minTimeMs: String(data.min_ms), maxTimeMs: String(data.checkpoint_ms), maxTimeMode: "fixed"
                }
                steps.push(voiceAnchor("open-pass-dropdown", row.number,
                    () => passTools.selector.indicator,
                    () => passTools.selector.openGuidedOption(index)))
                steps.push(voiceAnchor("select-pass", row.number,
                    () => passTools.selector.guidedOptionItem(index),
                    () => passTools.selector.activateGuidedOption(index)))
                steps.push(voiceAnchor("pass-window-pair", row.number,
                    () => modifierComposition.voiceWindowControl(index, row.id, true),
                    () => {
                        // Preview both ends together, so crossing the previous
                        // limit never presents an impossible intermediate range.
                        const value = localControl.visitGuidedPass(ticket, row.number, row.id)
                        return value.status === "staged" &&
                            modifierComposition.stageVoiceWindow(index, row.id, windowValues)
                    }))
            }
            if (data.navigate_ms !== undefined && data.navigate_ms !== null) {
                if (!voicePanel("inputs", steps)) { fail(); return }
                steps.push(voiceAnchor("window-navigation", 0, () => raceTimeline,
                    () => localControl.visitGuidedWindowNavigation(ticket)))
            }
        } else if (byPass) {
            if (!voicePanel("passes", steps)) { fail(); return }
            // Reopen the real selector for each row, even the one
            // that happened to be selected before the command began.
            for (const row of data.passes || []) {
                if (row.enabled_before === row.enabled_after)
                    continue
                const index = row.number - 1
                steps.push(voiceAnchor("open-pass-dropdown", row.number,
                    () => passTools.selector.indicator,
                    () => passTools.selector.openGuidedOption(index)))
                steps.push(voiceAnchor("select-pass", row.number,
                    () => passTools.selector.guidedOptionItem(index),
                    () => passTools.selector.activateGuidedOption(index)))
                steps.push(voiceAnchor("stage-pass", row.number,
                    () => modifierComposition.enabledControl(index, row.id, row.enabled_before),
                    () => {
                        const result = localControl.visitGuidedPass(ticket, row.number, row.id)
                        return result.status === "staged" && modifierComposition.displayPendingFlag(result.data)
                    }))
            }
        } else {
            const route = voiceRoute(key,data)
            if (!route || !voicePanel(route[0], steps)) { fail(); return }
            // In a short dock the footer is clipped, but the normal
            // selected-row context menu exposes the exact same action.
            // Use whichever real control is present once History is shown.
            if (key === "history.select") {
                const item = () => historyPanel.voiceEntry(data.row, data.group)
                const reveal = voiceAnchor("reveal-history-entry", data.row + 1,
                    () => historyPanel.voiceHistoryTable, () => historyPanel.revealVoiceEntry(data.row, data.group))
                reveal.skip = () => actionTrail.liveRect(item()).width > 0
                steps.push(reveal)
                steps.push(voiceAnchor("apply:" + key, data.row + 1, item, () => true))
            } else if (key === "history.open_copy") {
                const footerVisible = () => actionTrail.liveRect(route[1]()).width > 0
                const reveal = voiceAnchor("reveal-history-result", 0,
                    () => historyPanel.voiceHistoryTable, () => historyPanel.revealVoiceResultRow())
                reveal.skip = () => footerVisible() || actionTrail.liveRect(historyPanel.voiceResultRow()).width > 0
                steps.push(reveal)
                const menu = voiceAnchor("open-history-result-menu", 0,
                    () => historyPanel.voiceResultRow(), () => historyPanel.openVoiceResultMenu())
                menu.skip = footerVisible
                steps.push(menu)
                steps.push(voiceAnchor("apply:" + key, 0,
                    () => historyPanel.voiceResultMenuAction() || (footerVisible() ? route[1]() : null), () => true))
            } else if (key === "history.keep_selected" || key === "history.share_run" ||
                       key === "history.copy_inputs" || key === "history.use_setup") {
                // The selected row itself, revealed as for History copies.
                const reveal = voiceAnchor("reveal-history-result", 0,
                    () => historyPanel.voiceHistoryTable, () => historyPanel.revealVoiceResultRow())
                reveal.skip = () => actionTrail.liveRect(historyPanel.voiceResultRow()).width > 0
                steps.push(reveal)
                steps.push(voiceAnchor(reviewing ? "review:" + key : "apply:" + key, 0,
                    () => historyPanel.voiceResultRow(), () => true))
            } else {
                // Controls lower in a scrolled panel are brought into view first.
                const scrolls = {"results.copy_best": resultsScroll, "tas.keep_best": resultsScroll,
                                 "notifications.existing_job": resultsScroll, "notifications.cancel_existing": resultsScroll,
                                 "results.export": resultsScroll, "results.undo_export": resultsScroll,
                                 "results.copy_run_code": resultsScroll,
                                 "search.evaluate_base": resultsScroll, "search.cancel_evaluation": resultsScroll,
                                 "analysis.preview_attempts": resultsScroll, "search.use_cpu": searchScroll,
                                 "settings.cpu_workers": searchScroll, "search.set_strategy": searchScroll}
                if(!scrolls[key] && route[0]==="target")scrolls[key]=targetScroll
                if(!scrolls[key] && route[0]==="conditions")scrolls[key]=conditionsScroll
                if(!scrolls[key] && route[0]==="search" && key!=="search.horizon")scrolls[key]=searchScroll
                if(!scrolls[key] && route[0]==="results")scrolls[key]=resultsScroll
                if((key==="search.set_backend" && data.argument!=="cuda" && data.argument!=="hip") ||
                        key==="settings.cpu_workers"){
                    const detail=() => voiceSearchDevices.voiceCpuDevice()?.detailDisclosure
                    const expose=voiceAnchor("reveal-device-settings",0,() => searchScroll,() => window.revealVoiceItem(searchScroll,detail()))
                    expose.skip=() => voiceSearchDevices.openId==="cpu" || actionTrail.liveRect(detail()).width>0
                    steps.push(expose)
                    const expand=voiceAnchor("open-device-settings",0,detail,() => {voiceSearchDevices.openId="cpu"; return true})
                    expand.skip=() => voiceSearchDevices.openId==="cpu"
                    steps.push(expand)
                }
                if ((key==="search.set_option" || key==="search.randomize_seeds") && scrolls[key])addFoldVisits(steps,route[1],scrolls[key])
                if (scrolls[key]) {
                    const reveal = voiceAnchor("reveal:" + key, 0, () => scrolls[key],
                        () => window.revealVoiceItem(scrolls[key], route[1]()))
                    reveal.skip = () => actionTrail.liveRect(route[1]()).width > 0
                    steps.push(reveal)
                }
                if (key === "guide.open_first")
                    steps.push(voiceAnchor("open-help-guide",0,() => window.guideHelpAnchor(),() => window.openVoiceGuideMenu()))
                steps.push(voiceAnchor(reviewing ? "review:" + key : "apply:" + key, 0, route[1], () => true))
            }
        }
        const current = () => window.canOpenCommands && window.active &&
            (reviewing ? localVoiceBar.pendingReview && localVoiceBar.outcome.ticket === ticket
                       : localControl.guidedCurrent(ticket))
        const done = () => {
            if (reviewing) {
                localVoiceBar.showReview(ticket)
                return
            }
            if(!localControl.markGuidedArrival(ticket,key,actionTrail.lastActionFrame)){fail();return}
            const cue = key === "history.open_copy" ? "history-preflight"
                        : key === "guide.open_first" ? "guide-preflight" : "native-commit"
            actionTrail.aboutToAct(cue, 0, actionTrail.lastActionFrame)
            actionTrail.applying = true
            const result = localVoiceBar.completeGuide(ticket)
            if (key === "history.open_copy") historyPanel.closeVoiceResultMenu()
            if (key === "guide.open_first") window.closeVoiceGuideMenu()
            modifierComposition.synchronizePassModel()
            if (key === "search.compose") window.clearVoicePlan()
            else window.clearVoicePasses()
            actionTrail.applying = false
            actionTrail.phase = result.status
            if (result.status === "ok" || result.status === "accepted")
                actionTrail.observed(cue, 0, actionTrail.lastActionFrame)
        }
        if (!actionTrail.follow(key, steps, origin, current, done, fail))
            fail()
    }

    LocalActionTrail {
        id: actionTrail
        parent: Overlay.overlay
        session: window.session
        mode: localPalette.cueMode
    }
    LocalVoiceNotice {
        parent: Overlay.overlay
        bar: localVoiceBar
        sceneArea: window.framedRect
    }
    function presentLocalNewTab(result) {
        if (result.status === "prepared" && result.data?.opened_before_seek) {
            localVoiceBar.continueOpenedReplay(result)
            return
        }
        if (localPalette.visible && localPalette.result.command === result.command) {
            if (result.status !== "accepted") {
                localPalette.publish(result, null)
                return
            }
            // The new tab already exists; dismiss the typed palette
            // without cancelling the now-completed preflight.
            localPalette.close()
        }
        localVoiceBar.publish(result, false)
    }
    Connections {
        target: window.localControl
        function onHistoryCopyFinished(result) { window.presentLocalNewTab(result) }
        function onHistoryListingFinished(result) {
            if (localPalette.visible && localPalette.result.request === result.request)
                localPalette.publish(result, null)
            else if (localVoiceBar.outcome.request === result.request)
                localVoiceBar.publish(result, false)
        }
        function onFirstRunFinished(result) { window.presentLocalNewTab(result) }
        function onGuidedInterrupted(ticket) {
            actionTrail.clear(true)
            window.clearVoicePresentation()
            window.clearVoicePlan()
            localVoiceBar.interrupt(ticket)
        }
    }
    Connections {
        target: window.controller
        function onModifierPassesChanged() {
            if (actionTrail.active && (actionTrail.action.startsWith("passes.") ||
                actionTrail.action === "search.compose") && !actionTrail.applying)
                actionTrail.clear()
        }
        function onLocalSearchBaseline(report) { localVoiceBar.watchReady(report) }
        function onLocalSearchPing(report) { localVoiceBar.ping(report) }
    }
    onCanOpenCommandsChanged: if (!canOpenCommands && localPalette.visible) localPalette.close()
    Connections {
        target: window
        function onActiveChanged() {
            if (!window.active && localPalette.visible)
                localPalette.close()
        }
    }

    // "Go to..." from the race keys: a box over the race view, the last
    // place typed ready to go to again or change.
    Popup {
        id: goToPopup
        objectName: "goToPopup"
        parent: Overlay.overlay
        x: Math.round((parent.width - width) / 2)
        y: Math.round(parent.height * 0.18)
        width: 340
        padding: 12
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: GlassPopupBackground {}
        onOpened: {
            goToBox.error = ""
            goToBox.field.text = raceControls.lastGoTo
            goToBox.field.selectAll()
            goToBox.field.forceActiveFocus()
        }
        onClosed: manualInputFocus.forceActiveFocus()
        contentItem: GoToField {
            id: goToBox
            raceControls: raceControls
            onWent: goToPopup.close()
        }
    }

    SetupsDialog {
        id: setupsDialog
        parent: Overlay.overlay
        library: window.setups
        tabs: window.tabs
        viewer: window.viewer
        viewport: viewport
        previewText: window.attemptPreviewText
    }
    Connections {
        target: window.setups
        function onUsed(message) { shareCodeNotice.show(message, false) }
        function onRefused(reason) { shareCodeNotice.show(reason, true) }
    }

    PreferencesDialog {
        id: preferencesDialog
        objectName: "preferencesDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(560, window.uiWidth - 32)
        mcp: window.mcp
        voiceModules: window.voiceModules
        voiceBar: localVoiceBar
        commandPalette: localPalette
        remote: window.remote
        raceControls: raceControls
        gamepad: window.viewer.gamepad
        tabs: window.tabs
        controller: window.controller
    }

    // m:ss.cc
    function raceTimeText(ms) {
        const centis = Math.max(0, Math.round(ms / 10))
        const minutes = Math.floor(centis / 6000)
        const seconds = Math.floor(centis / 100) % 60
        return minutes + ":" + String(seconds).padStart(2, "0") + "." + String(centis % 100).padStart(2, "0")
    }

    GlassDialog {
        id: glassLookPopup
        objectName: "glassLookPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(380, window.uiWidth - 32)
        title: qsTr("Glass look")
        modal: true
        dim: false
        closePolicy: Popup.CloseOnEscape

        contentItem: ColumnLayout {
            spacing: 8

            ThemedCheckBox {
                objectName: "solidPanelsCheckBox"
                text: qsTr("Solid panels")
                checked: AppTheme.solidPanels
                onToggled: AppTheme.solidPanels = checked
            }
            LookSlider {
                text: qsTr("Darkening")
                enabled: !AppTheme.solidPanels
                from: 0
                to: 0.85
                value: AppTheme.darkening
                onMoved: value => AppTheme.darkening = value
            }
            LookSlider {
                text: qsTr("Blur")
                enabled: !AppTheme.solidPanels
                from: 0
                to: 1.0
                value: AppTheme.blur
                onMoved: value => AppTheme.blur = value
            }
            LookSlider {
                text: qsTr("Edge bend")
                enabled: !AppTheme.solidPanels
                from: 0
                to: 32
                value: AppTheme.edgeBend
                onMoved: value => AppTheme.edgeBend = value
            }
            LookSlider {
                text: qsTr("Shadow")
                from: 0
                to: 1
                value: AppTheme.shadowStrength
                onMoved: value => AppTheme.shadowStrength = value
            }
            LookSlider {
                text: qsTr("Shadow size")
                from: 0
                to: 1.5
                value: AppTheme.shadowSize
                onMoved: value => AppTheme.shadowSize = value
            }
            LookSlider {
                text: qsTr("Corners")
                from: 0
                to: 32
                value: AppTheme.cornerRadius
                onMoved: value => AppTheme.cornerRadius = value
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6

                ThemedButton {
                    objectName: "glassLookReset"
                    text: qsTr("Reset")
                    onClicked: {
                        AppTheme.solidPanels = false
                        AppTheme.darkening = AppTheme.defaultDarkening
                        AppTheme.blur = AppTheme.defaultBlur
                        AppTheme.edgeBend = AppTheme.defaultEdgeBend
                        AppTheme.shadowStrength = AppTheme.defaultShadowStrength
                        AppTheme.shadowSize = AppTheme.defaultShadowSize
                        AppTheme.cornerRadius = AppTheme.defaultCornerRadius
                    }
                }
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "glassLookClose"
                    text: qsTr("Close")
                    onClicked: glassLookPopup.close()
                }
            }
        }
    }

    // ---- race view, with the glass panels over it ---------------------------
    // The race view fills the window; docked and floating panels both sit
    // over it, so docking never moves or resizes the view. The ambient layer
    // only shows when the view is smaller than the window.
    readonly property rect raceRect: Qt.rect(0, 0, Math.max(1, window.width),
                                             Math.max(1, window.height))
    // The part of the race view the cameras frame, as the race view of
    // releases: between the docked side columns, over the window's full
    // height (its header and transport sat over the picture). The rest of
    // the window carries the same picture on.
    readonly property rect framedRect: {
        const zoom = AppTheme.zoom
        const c = dockSpace.layout.center
        const a = dockSpace.area
        const g = AppTheme.gap
        const ox = dockSpace.x * zoom
        const left = c.x <= a.x + 0.5 ? 0 : ox + (c.x - g) * zoom
        const right = c.x + c.width >= a.x + a.width - 0.5
                      ? window.width : ox + (c.x + c.width + g) * zoom
        return Qt.rect(left, 0, Math.max(1, right - left),
                       Math.max(1, window.height))
    }
    // The ray from the camera through (x, y) of a race view, as its camera's
    // projection draws it. Qt's pick(), pickAll() and mapTo3DScene() leave
    // out the framing of a custom projection (off-centre, between docked
    // panels), so they missed what is drawn: gizmos could not be grabbed.
    function framedRay(view, x, y) {
        const camera = view.camera
        const p = camera.projection
        const nx = 2 * x / Math.max(1, view.width) - 1
        const ny = 1 - 2 * y / Math.max(1, view.height)
        const local = Qt.vector3d((nx + p.m13) / p.m11, (ny + p.m23) / p.m22, -1)
        return { origin: camera.scenePosition,
                 direction: camera.sceneRotation.times(local).normalized() }
    }
    // Inverse of framedRay. Use the same custom off-centre projection when
    // judging the pixel distance to a collision vertex.
    function framedPixel(view, point) {
        const camera = view.camera
        const p = camera.projection
        const delta = point.minus(camera.scenePosition)
        const dot = axis => delta.x * axis.x + delta.y * axis.y + delta.z * axis.z
        const right = dot(camera.sceneRotation.times(Qt.vector3d(1, 0, 0)))
        const up = dot(camera.sceneRotation.times(Qt.vector3d(0, 1, 0)))
        const depth = dot(camera.sceneRotation.times(Qt.vector3d(0, 0, -1)))
        if (!(depth > 0.0001)) return Qt.point(Infinity, Infinity)
        return Qt.point((1 + p.m11 * right / depth - p.m13) * view.width / 2,
                        (1 - p.m22 * up / depth + p.m23) * view.height / 2)
    }
    // What (x, y) of a race view shows, nearest first: pickAll() as drawn.
    function framedPickAll(view, x, y) {
        const ray = framedRay(view, x, y)
        return view.rayPickAll(ray.origin, ray.direction)
                   .sort((a, b) => a.distance - b.distance)
    }
    // The nearest of them (with objectHit null when there is none): pick() as drawn.
    function framedPick(view, x, y) {
        const hits = framedPickAll(view, x, y)
        return hits.length ? hits[0] : { objectHit: null, scenePosition: Qt.vector3d(0, 0, 0), distance: Infinity }
    }
    // A camera's projection over the whole race view that shows the framed
    // part as a camera of that size and vertical field of view would.
    function framedProjection(fieldOfView, near, far) {
        const width = Math.max(1, raceRect.width)
        const height = Math.max(1, raceRect.height)
        const r = framedRect
        const focal = r.height / 2 / Math.tan(fieldOfView * Math.PI / 360)
        const cx = r.x + r.width / 2
        const cy = r.y + r.height / 2
        return Qt.matrix4x4(2 * focal / width, 0, 1 - 2 * cx / width, 0,
                            0, 2 * focal / height, 2 * cy / height - 1, 0,
                            0, 0, -(far + near) / (far - near),
                            -2 * far * near / (far - near),
                            0, 0, -1, 0)
    }

    Item {
        id: raceLayer
        objectName: "raceLayer"
        anchors.fill: parent

        Binding {
            target: AppTheme
            property: "glassAvailable"
            value: raceLayer.GraphicsInfo.api !== GraphicsInfo.Software
        }

        Rectangle {
            anchors.fill: parent
            color: AppTheme.window
        }

        // Hidden behind the race view; its texture feeds the glass.
        MultiEffect {
            id: blurredRace
            x: raceBackdrop.x
            y: raceBackdrop.y
            width: raceBackdrop.width
            height: raceBackdrop.height
            visible: AppTheme.glassAvailable
            source: raceBackdrop
            autoPaddingEnabled: false
            blurEnabled: true
            blur: 1.0
            blurMax: 64
            layer.enabled: AppTheme.glassAvailable
            layer.textureSize: Qt.size(Math.max(1, width / 2), Math.max(1, height / 2))
        }

        // The panels, blurred, for the glass of popups (lists, menus,
        // dialogs) so the text under them does not show through. Drawn
        // under the race view, and there only while such a popup is open: a
        // capture kept between popups holds on to every piece of the panels
        // replaced since the last one (gigabytes over a long search), then
        // lets them all go at once when the next popup opens (minutes).
        // Taken again once a second, not every frame: blurred, the panels
        // need no more, and capturing and blurring the whole window each
        // frame made menus answer the mouse late on slower graphics cards.
        Loader {
            anchors.fill: parent
            active: AppTheme.glassAvailable && AppTheme.panelViewers > 0
            sourceComponent: Item {
                ShaderEffectSource {
                    id: panelCapture
                    anchors.fill: parent
                    sourceItem: ui
                    hideSource: false
                    live: false
                    textureSize: Qt.size(Math.max(1, width / 2), Math.max(1, height / 2))
                }
                Timer {
                    interval: 1000
                    running: true
                    repeat: true
                    onTriggered: panelCapture.scheduleUpdate()
                }
                MultiEffect {
                    id: panelsBlurred
                    anchors.fill: parent
                    source: panelCapture
                    autoPaddingEnabled: false
                    blurEnabled: true
                    blur: 0.8
                    blurMax: 48
                    layer.enabled: true
                    layer.textureSize: Qt.size(Math.max(1, width / 2), Math.max(1, height / 2))
                }
                Component.onCompleted: AppTheme.panelsBlurred = panelsBlurred
                Component.onDestruction: AppTheme.panelsBlurred = null
            }
        }

        ShaderEffect {
            id: ambient
            anchors.fill: parent
            visible: AppTheme.glassAvailable
            property vector2d itemSize: Qt.vector2d(width, height)
            property vector2d viewOrigin: Qt.vector2d(raceBackdrop.x, raceBackdrop.y)
            property vector2d viewSize: Qt.vector2d(raceBackdrop.width, raceBackdrop.height)
            property real dim: 0.05
            property var blurSource: blurredRace
            fragmentShader: "qrc:/glass/shaders/ambient.frag.qsb"
        }

        Item {
            id: raceBackdrop
            objectName: "raceBackdrop"
            x: window.raceRect.x
            y: window.raceRect.y
            width: window.raceRect.width
            height: window.raceRect.height
            layer.enabled: AppTheme.glassAvailable

            Rectangle {
                anchors.fill: parent
                color: AppTheme.window
            }

            Item {
                id: viewport
                objectName: "raceViewport"
                anchors.fill: parent
                visible: Preferences.viewerVisible
                         && !window.codeEditorExpanded
                onVisibleChanged: {
                    if (!visible) releaseFreeMovement()
                }

                property real orbitYaw: 35
                property real orbitPitch: -20
                property real orbitDistance: 38
                property real cameraFieldOfView: 55
                // the free camera's, vertical as the game's (its free camera:
                // 70°); the mouse wheel changes it, remembered
                property real freeCameraFieldOfView: Number(Preferences.uiSetting("freeCameraFieldOfView", 70))
                onFreeCameraFieldOfViewChanged: Preferences.setUiSetting("freeCameraFieldOfView", freeCameraFieldOfView)
                property bool freeCamera: false
                property bool orbitalCamera: false
                property bool pointPlacementActive: false
                property var wheelVertexPlacement: null
                property string wheelVertexHint: ""
                readonly property bool wheelVertexPlacementActive: wheelVertexPlacement !== null
                    && targetMouseEditingAllowed && triggersEditing
                    && window.viewer === wheelVertexPlacement.viewer && window.viewer.loaded
                    && !window.viewer.loading && window.viewer.wireframeShown
                    && window.targetController.poseTargets === wheelVertexPlacement.targets
                    && wheelVertexPlacement.targets.editedTarget.id === wheelVertexPlacement.id
                    && wheelVertexPlacement.targets.editedTarget.wheel === wheelVertexPlacement.wheel
                onWheelVertexPlacementActiveChanged: {
                    if (!wheelVertexPlacementActive) wheelVertexPlacement = null
                }
                onPointPlacementActiveChanged: {
                    if (pointPlacementActive) wheelVertexPlacement = null
                }
                function startWheelVertexPlacement(targets, id, wheel) {
                    if (wheelVertexPlacementActive) {
                        wheelVertexPlacement = null
                        return
                    }
                    pointPlacementActive = false
                    wheelVertexHint = qsTr("Click a wireframe corner. Esc cancels.")
                    wheelVertexPlacement = { targets, id, wheel, viewer: window.viewer }
                    if (wheelVertexPlacementActive) manualInputFocus.forceActiveFocus()
                    else wheelVertexPlacement = null
                }
                function pickWheelVertex(x, y) {
                    if (!wheelVertexPlacementActive) return
                    const ray = window.framedRay(rasterMapView, x, y)
                    const candidates = []
                    for (const point of window.viewer.collisionVerticesAtRay(ray.origin, ray.direction)) {
                        const pixel = window.framedPixel(rasterMapView, point)
                        const delta = Math.hypot(pixel.x - x, pixel.y - y)
                        if (isFinite(delta) && delta <= 12)
                            candidates.push({ point: point, delta: delta })
                    }
                    candidates.sort((a, b) => a.delta - b.delta)
                    if (candidates.length === 0) {
                        wheelVertexHint = qsTr("Click closer to a visible wireframe corner.")
                        return
                    }
                    const best = candidates[0]
                    if (candidates.some(v => v.delta <= best.delta + 1
                                          && v.point.minus(best.point).length() > 0.001)) {
                        wheelVertexHint = qsTr("Two corners overlap here. Zoom in or change the view.")
                        return
                    }
                    const pick = wheelVertexPlacement
                    pick.targets.placeLockedWheelOnVertex(pick.id, pick.wheel, best.point)
                    wheelVertexPlacement = null
                }
                readonly property bool targetMouseEditingAllowed:
                    !window.targetController.running && !Preferences.targetMouseEditingLocked
                onTargetMouseEditingAllowedChanged: {
                    if (!targetMouseEditingAllowed) {
                        viewport.gizmo.endDrag()
                        endCustomInteraction()
                        pointPlacementActive = false
                        wheelVertexPlacement = null
                        cuboidPointerCaptured = false
                        editHistory.endGesture()
                    }
                }
                Connections {
                    target: window.targetController
                    function onEvaluationTargetIdChanged() {
                        if (!evaluationOverlay.showsPoint)
                            viewport.pointPlacementActive = false
                    }
                    function onRunningChanged() {
                        if (window.targetController.running)
                            viewport.pointPlacementActive = false
                    }
                }
                Connections {
                    target: window.viewer
                    function onSceneChanged() { viewport.wheelVertexPlacement = null }
                }
                readonly property vector3d sceneCameraPosition:
                    viewCamera.scenePosition
                readonly property var sceneCameraRotation:
                    viewCamera.sceneRotation
                // A car turned as the camera looks: a camera looks along its
                // -Z with its +X to the right, a car drives along its +Z with
                // its +X to the left (half a turn about the up axis apart).
                readonly property var sceneCameraCarRotation:
                    viewCamera.sceneRotation.times(Qt.quaternion(0, 0, 1, 0))
                property vector3d freeCameraPosition:
                    Qt.vector3d(0, 0, 0)
                function renderTelemetry(script) {
                    // These explicit reads keep the binding live while the
                    // C++ formatter samples the selected run internally.
                    const timelineTime = window.viewer.timeMs
                    const selectedCarPosition = window.viewer.carPosition
                    const context = evaluationOverlay.telemetryContext
                    const frame = evaluationOverlay.projectionFrame
                    return window.viewer.renderTelemetryWithContext(
                                script, frame ? frame[0] : viewCamera.scenePosition,
                                context, true)
                }
                readonly property bool carCameraActive:
                    !freeCamera && !orbitalCamera && !cuboidFocused
                    && window.viewer.carCameraAvailable
                    && window.viewer.runCount > 0
                readonly property vector3d cameraForward: {
                    if (carCameraActive) {
                        const dx = window.viewer.carCameraTarget.x
                                 - window.viewer.carCameraPosition.x
                        const dy = window.viewer.carCameraTarget.y
                                 - window.viewer.carCameraPosition.y
                        const dz = window.viewer.carCameraTarget.z
                                 - window.viewer.carCameraPosition.z
                        const length = Math.sqrt(dx * dx + dy * dy
                                               + dz * dz)
                        if (length > 0.000001)
                            return Qt.vector3d(dx / length, dy / length,
                                               dz / length)
                    }
                    const yaw = orbitYaw * Math.PI / 180
                    const pitch = orbitPitch * Math.PI / 180
                    const pitchCos = Math.cos(pitch)
                    return Qt.vector3d(
                        -Math.sin(yaw) * pitchCos,
                        Math.sin(pitch),
                        -Math.cos(yaw) * pitchCos)
                }
                readonly property vector3d freeCameraTarget:
                    Qt.vector3d(
                        freeCameraPosition.x
                            + cameraForward.x * orbitDistance,
                        freeCameraPosition.y
                            + cameraForward.y * orbitDistance,
                        freeCameraPosition.z
                            + cameraForward.z * orbitDistance)
                property bool hasObjectFocus: false
                property bool cuboidFocused: false
                property int exactWhiteboardBoardIndex: -1
                property string exactWhiteboardBoardId: ""
                property int lastFocusedWhiteboardIndex: -1
                property string lastFocusedWhiteboardId: ""
                property vector3d cuboidFocusCenter:
                    Qt.vector3d(0, 0, 0)
                readonly property vector3d cameraTarget:
                    freeCamera ? freeCameraTarget
                    : cuboidFocused ? cuboidFocusCenter
                    : carCameraActive
                      ? window.viewer.carCameraTarget
                      : window.viewer.carPosition
                readonly property string cameraFocusMode:
                    freeCamera ? "free"
                    : cuboidFocused ? "object"
                    : orbitalCamera ? "orbital"
                    : carCameraActive ? "preset" : "car"
                property bool freeMoveForward: false
                property bool freeMoveBackward: false
                property bool freeMoveLeft: false
                property bool freeMoveRight: false
                property bool freeMoveUp: false
                property bool freeMoveDown: false
                // PageUp / PageDown: up and down as the camera looks (the
                // game's free camera), E and C straight up and down
                property bool freeMoveViewUp: false
                property bool freeMoveViewDown: false
                property real freeMoveSpeed: 0
                property real freeMoveStartedAt: 0
                property real freeMoveLastStepAt: 0
                readonly property real freeMoveInitialSpeed: 9
                readonly property real freeMoveAcceleration: 30
                readonly property real freeMoveMaximumSpeed: 360
                property real viewRotationTargetYaw: orbitYaw
                property real viewRotationTargetPitch: orbitPitch
                property bool viewRotationSmoothing: false
                // the handles of the trigger being edited: a car pose's, or a box's
                readonly property BoxGizmo gizmo:
                    window.targetController.editedTriggerKind === "pose" ? poseGizmo : boxGizmo
                readonly property bool cuboidDragActive: gizmo.dragged !== ""
                property bool cuboidPointerCaptured: false
                property real cuboidDragX: 0
                property real cuboidDragY: 0
                property bool customVertexDragActive: false
                property int customVertexDragIndex: -1
                property bool customDepthDragActive: false
                property bool exportingWhiteboardImage: false
                property url whiteboardImageExportUrl: ""

                function hasFreeMovement() {
                    return freeMoveForward || freeMoveBackward
                        || freeMoveLeft || freeMoveRight
                        || freeMoveUp || freeMoveDown
                        || freeMoveViewUp || freeMoveViewDown
                }

                function releaseFreeMovement() {
                    freeMoveForward = false
                    freeMoveBackward = false
                    freeMoveLeft = false
                    freeMoveRight = false
                    freeMoveUp = false
                    freeMoveDown = false
                    freeMoveViewUp = false
                    freeMoveViewDown = false
                    freeMoveSpeed = 0
                    freeMoveStartedAt = 0
                    freeMoveLastStepAt = 0
                    freeCameraMovementTimer.stop()
                }

                function setFreeMovement(direction, active) {
                    const hadMovement = hasFreeMovement()
                    if (direction === "forward")
                        freeMoveForward = active
                    else if (direction === "backward")
                        freeMoveBackward = active
                    else if (direction === "left")
                        freeMoveLeft = active
                    else if (direction === "right")
                        freeMoveRight = active
                    else if (direction === "up")
                        freeMoveUp = active
                    else if (direction === "down")
                        freeMoveDown = active
                    else if (direction === "viewUp")
                        freeMoveViewUp = active
                    else if (direction === "viewDown")
                        freeMoveViewDown = active
                    else
                        return false

                    const hasMovement = hasFreeMovement()
                    if (!hadMovement && hasMovement) {
                        const now = Date.now()
                        freeMoveStartedAt = now
                        freeMoveLastStepAt = now
                        freeMoveSpeed = freeMoveInitialSpeed
                        freeCameraMovementTimer.start()
                    } else if (!hasMovement) {
                        releaseFreeMovement()
                    }
                    return true
                }

                function freeMovementForKey(key) {
                    if (key === Qt.Key_Up || key === Qt.Key_W
                            || key === Qt.Key_Z)
                        return "forward"
                    if (key === Qt.Key_Down || key === Qt.Key_S)
                        return "backward"
                    if (key === Qt.Key_Left || key === Qt.Key_A
                            || key === Qt.Key_Q)
                        return "left"
                    if (key === Qt.Key_Right || key === Qt.Key_D)
                        return "right"
                    if (key === Qt.Key_E)
                        return "up"
                    if (key === Qt.Key_C)
                        return "down"
                    if (key === Qt.Key_PageUp)
                        return "viewUp"
                    if (key === Qt.Key_PageDown)
                        return "viewDown"
                    return ""
                }

                function handleCameraPresetKey(event, active) {
                    const key = raceControls.numberRowKey(event)
                    let preset = 0
                    if (key === Qt.Key_1)
                        preset = 1
                    else if (key === Qt.Key_2)
                        preset = 2
                    else if (key === Qt.Key_3)
                        preset = 3
                    else if (key === Qt.Key_7) {
                        event.accepted = true
                        if (active && !event.isAutoRepeat)
                            enableFreeCamera()
                        return true
                    } else {
                        return false
                    }
                    event.accepted = true
                    if (active && !event.isAutoRepeat
                            && window.viewer.runCount > 0
                            && window.viewer.carCameras.includes(preset)) {
                        window.viewer.cameraPreset = preset
                        focusCurrentCar()
                    }
                    return true
                }

                function handleFreeCameraKey(event, active) {
                    if (!freeCamera)
                        return false
                    const direction = freeMovementForKey(raceControls.latinKey(event))
                    if (direction.length === 0)
                        return false
                    event.accepted = true
                    if (!event.isAutoRepeat)
                        setFreeMovement(direction, active)
                    return true
                }

                function stepFreeCameraMovement(timestamp) {
                    if (!freeCamera) {
                        releaseFreeMovement()
                        return false
                    }
                    if (!hasFreeMovement())
                        return false
                    const now = Number.isFinite(timestamp)
                              ? timestamp : Date.now()
                    if (freeMoveStartedAt <= 0)
                        freeMoveStartedAt = now
                    if (freeMoveLastStepAt <= 0)
                        freeMoveLastStepAt = now
                    const elapsed = Math.max(
                        0, (now - freeMoveStartedAt) / 1000)
                    const delta = Math.max(
                        0,
                        Math.min(0.05,
                                 (now - freeMoveLastStepAt) / 1000))
                    freeMoveLastStepAt = now
                    freeMoveSpeed = Math.min(
                        freeMoveMaximumSpeed,
                        freeMoveInitialSpeed
                            + elapsed * freeMoveAcceleration)
                    if (delta <= 0)
                        return true

                    const yaw = orbitYaw * Math.PI / 180
                    const pitch = orbitPitch * Math.PI / 180
                    const pitchCos = Math.cos(pitch)
                    const forward = Qt.vector3d(
                        -Math.sin(yaw) * pitchCos,
                        Math.sin(pitch),
                        -Math.cos(yaw) * pitchCos)
                    const right = Qt.vector3d(
                        Math.cos(yaw), 0, -Math.sin(yaw))
                    let x = 0
                    let y = 0
                    let z = 0
                    if (freeMoveForward) {
                        x += forward.x
                        y += forward.y
                        z += forward.z
                    }
                    if (freeMoveBackward) {
                        x -= forward.x
                        y -= forward.y
                        z -= forward.z
                    }
                    if (freeMoveRight) {
                        x += right.x
                        z += right.z
                    }
                    if (freeMoveLeft) {
                        x -= right.x
                        z -= right.z
                    }
                    if (freeMoveUp)
                        y += 1
                    if (freeMoveDown)
                        y -= 1
                    // (the camera's up: right × forward)
                    const viewUp = Qt.vector3d(
                        right.y * forward.z - right.z * forward.y,
                        right.z * forward.x - right.x * forward.z,
                        right.x * forward.y - right.y * forward.x)
                    if (freeMoveViewUp) {
                        x += viewUp.x
                        y += viewUp.y
                        z += viewUp.z
                    }
                    if (freeMoveViewDown) {
                        x -= viewUp.x
                        y -= viewUp.y
                        z -= viewUp.z
                    }
                    const length = Math.sqrt(x * x + y * y + z * z)
                    if (length <= 0.000001)
                        return true
                    const distance = freeMoveSpeed * delta / length
                    freeCameraPosition = Qt.vector3d(
                        freeCameraPosition.x + x * distance,
                        freeCameraPosition.y + y * distance,
                        freeCameraPosition.z + z * distance)
                    return true
                }

                function zoomOrbit(wheelDeltaY) {
                    if (freeCamera && !carCameraActive) {
                        freeCameraFieldOfView = Math.max(20, Math.min(110,
                            freeCameraFieldOfView - wheelDeltaY / 24))
                        return true
                    }
                    if (carCameraActive || freeCamera)
                        return false
                    leaveExactWhiteboardView()
                    const factor = Math.exp(-wheelDeltaY / 1200)
                    orbitDistance = Math.max(
                        3, Math.min(1000, orbitDistance * factor))
                    return true
                }

                function beginViewRotation() {
                    viewRotationTargetYaw = orbitYaw
                    viewRotationTargetPitch = orbitPitch
                    viewRotationSmoothing = false
                }

                function updateViewRotation(deltaX, deltaY) {
                    if (carCameraActive)
                        return
                    if (!freeCamera) {
                        orbitYaw -= deltaX
                        orbitPitch = Math.max(
                            -85, Math.min(85, orbitPitch - deltaY))
                        viewRotationTargetYaw = orbitYaw
                        viewRotationTargetPitch = orbitPitch
                        viewRotationSmoothing = false
                        return
                    }
                    viewRotationTargetYaw -= deltaX * 0.5
                    viewRotationTargetPitch = Math.max(
                        -85,
                        Math.min(85,
                                 viewRotationTargetPitch - deltaY * 0.5))
                    viewRotationSmoothing = true
                }

                function stepViewRotation(frameTime) {
                    if (!viewRotationSmoothing)
                        return false
                    const seconds = Math.max(
                        0,
                        Math.min(0.05,
                                 Number.isFinite(frameTime)
                                 ? frameTime : 1 / 60))
                    const blend = 1 - Math.exp(-24 * seconds)
                    orbitYaw += (viewRotationTargetYaw - orbitYaw) * blend
                    orbitPitch += (viewRotationTargetPitch - orbitPitch)
                        * blend
                    if (Math.abs(viewRotationTargetYaw - orbitYaw) < 0.001
                            && Math.abs(viewRotationTargetPitch
                                        - orbitPitch) < 0.001) {
                        orbitYaw = viewRotationTargetYaw
                        orbitPitch = viewRotationTargetPitch
                        viewRotationSmoothing = false
                    }
                    return true
                }

                function enableFreeCamera() {
                    window.viewer.releaseManualInputs()
                    orbitalCamera = false
                    const wasCarCamera = carCameraActive
                    const forward = cameraForward
                    const position = freeCamera
                        ? freeCameraPosition
                        : wasCarCamera
                          ? window.viewer.carCameraPosition
                          : Qt.vector3d(
                                cameraTarget.x
                                    - forward.x * orbitDistance,
                                cameraTarget.y
                                    - forward.y * orbitDistance,
                                cameraTarget.z
                                    - forward.z * orbitDistance)
                    if (wasCarCamera) {
                        const dx = window.viewer.carCameraTarget.x
                                 - position.x
                        const dy = window.viewer.carCameraTarget.y
                                 - position.y
                        const dz = window.viewer.carCameraTarget.z
                                 - position.z
                        orbitDistance = Math.max(
                            0.1, Math.sqrt(dx * dx + dy * dy + dz * dz))
                        orbitPitch = Math.asin(
                            Math.max(-1, Math.min(1, forward.y)))
                            * 180 / Math.PI
                        orbitYaw = Math.atan2(-forward.x, -forward.z)
                            * 180 / Math.PI
                    }
                    beginViewRotation()
                    freeCameraPosition = Qt.vector3d(
                        position.x, position.y, position.z)
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    cameraFieldOfView = 55
                    freeCamera = true
                    cuboidFocused = false
                }

                function leaveExactWhiteboardView() {
                    if (exactWhiteboardBoardIndex < 0)
                        return
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    cameraFieldOfView = 55
                }

                function enableOrbitalCamera() {
                    window.viewer.releaseManualInputs()
                    releaseFreeMovement()
                    beginViewRotation()
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    cameraFieldOfView = 55
                    freeCamera = false
                    cuboidFocused = false
                    orbitalCamera = true
                }

                function focusCurrentCar() {
                    releaseFreeMovement()
                    beginViewRotation()
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    cameraFieldOfView = 55
                    freeCamera = false
                    cuboidFocused = false
                    orbitalCamera = false
                }

                function resetCameraFocus() {
                    focusCurrentCar()
                    hasObjectFocus = false
                    lastFocusedWhiteboardIndex = -1
                    lastFocusedWhiteboardId = ""
                    cuboidFocusCenter = Qt.vector3d(0, 0, 0)
                }

                function whiteboardIndexForId(id) {
                    if (id.length === 0)
                        return -1
                    const boards = window.viewer.whiteboard.boards
                    for (let index = 0; index < boards.length; ++index) {
                        if (boards[index].id === id)
                            return index
                    }
                    return -1
                }

                function synchronizeWhiteboardFocus() {
                    if (lastFocusedWhiteboardId.length === 0)
                        return
                    const index = whiteboardIndexForId(
                        lastFocusedWhiteboardId)
                    const board = index >= 0
                        ? window.viewer.whiteboard.boards[index] : null
                    if (!board || !board.isCurrentMap) {
                        enableFreeCamera()
                        lastFocusedWhiteboardIndex = -1
                        lastFocusedWhiteboardId = ""
                        hasObjectFocus = false
                        return
                    }
                    lastFocusedWhiteboardIndex = index
                    if (exactWhiteboardBoardId ===
                            lastFocusedWhiteboardId) {
                        exactWhiteboardBoardIndex = index
                    }
                }

                function focusLastObject() {
                    if (!hasObjectFocus)
                        return
                    const whiteboardIndex = whiteboardIndexForId(
                        lastFocusedWhiteboardId)
                    if (whiteboardIndex >= 0) {
                        const board = window.viewer.whiteboard.boards[
                            whiteboardIndex]
                        if (board && board.isCurrentMap) {
                            restoreWhiteboardView(board)
                            return
                        }
                    }
                    releaseFreeMovement()
                    beginViewRotation()
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    cameraFieldOfView = 55
                    freeCamera = false
                    cuboidFocused = true
                    orbitalCamera = false
                }

                function focusCuboid(center, size) {
                    releaseFreeMovement()
                    beginViewRotation()
                    exactWhiteboardBoardIndex = -1
                    exactWhiteboardBoardId = ""
                    lastFocusedWhiteboardIndex = -1
                    lastFocusedWhiteboardId = ""
                    cameraFieldOfView = 55
                    cuboidFocusCenter = center
                    hasObjectFocus = true
                    freeCamera = false
                    cuboidFocused = true
                    orbitalCamera = false
                    orbitDistance = Math.max(
                        3,
                        Math.min(1000,
                                 Math.max(size.x, size.y, size.z) * 2.4))
                }

                function captureWhiteboardView() {
                    const camera = viewCamera.scenePosition
                    const target = cameraTarget
                    const viewportWidth = Math.max(1, width)
                    const viewportHeight = Math.max(1, height)
                    const contentX = 0
                    const contentY = Math.min(
                        1, whiteboardOverlay.boardTop / viewportHeight)
                    const contentWidth = 1
                    const contentHeight = Math.max(
                        0.000001, 1 - contentY)
                    const planeDistance = Math.max(
                        viewCamera.clipNear * 2,
                        Math.min(
                            Math.max(0.05, orbitDistance - 0.01),
                            Math.max(0.05, orbitDistance * 0.32)))
                    const fullHeight = 2 * Math.tan(
                        cameraFieldOfView * Math.PI / 360)
                        * planeDistance
                    const fullWidth = fullHeight
                        * viewportWidth / viewportHeight
                    const planeWidth = fullWidth * contentWidth
                    const planeHeight = fullHeight * contentHeight
                    const contentCenterX =
                        contentX + contentWidth * 0.5
                    const contentCenterY =
                        contentY + contentHeight * 0.5
                    const rightOffset =
                        fullWidth * (contentCenterX - 0.5)
                    const upOffset =
                        fullHeight * (0.5 - contentCenterY)
                    const yaw = orbitYaw * Math.PI / 180
                    const pitch = orbitPitch * Math.PI / 180
                    const right = Qt.vector3d(
                        Math.cos(yaw), 0, -Math.sin(yaw))
                    const up = Qt.vector3d(
                        Math.sin(yaw) * Math.sin(pitch),
                        Math.cos(pitch),
                        Math.cos(yaw) * Math.sin(pitch))
                    return {
                        "projection": "perspective-vertical",
                        "fieldOfView": cameraFieldOfView,
                        "planeDistance": planeDistance,
                        "viewportWidth": viewportWidth,
                        "viewportHeight": viewportHeight,
                        "contentX": contentX,
                        "contentY": contentY,
                        "contentWidth": contentWidth,
                        "contentHeight": contentHeight,
                        "canvasWidth": Math.max(
                            1, whiteboardOverlay.width),
                        "canvasHeight": Math.max(
                            1,
                            whiteboardOverlay.height
                            - whiteboardOverlay.boardTop),
                        "targetX": target.x,
                        "targetY": target.y,
                        "targetZ": target.z,
                        "yaw": orbitYaw,
                        "pitch": orbitPitch,
                        "distance": orbitDistance,
                        "planeX": camera.x
                                  + cameraForward.x * planeDistance
                                  + right.x * rightOffset
                                  + up.x * upOffset,
                        "planeY": camera.y
                                  + cameraForward.y * planeDistance
                                  + right.y * rightOffset
                                  + up.y * upOffset,
                        "planeZ": camera.z
                                  + cameraForward.z * planeDistance
                                  + right.z * rightOffset
                                  + up.z * upOffset,
                        "planeWidth": planeWidth,
                        "planeHeight": planeHeight
                    }
                }

                function restoreWhiteboardView(board) {
                    releaseFreeMovement()
                    cuboidFocusCenter = Qt.vector3d(
                        board.targetX,
                        board.targetY,
                        board.targetZ)
                    hasObjectFocus = true
                    freeCamera = false
                    cuboidFocused = true
                    orbitalCamera = false
                    orbitYaw = board.yaw
                    orbitPitch = board.pitch
                    beginViewRotation()
                    orbitDistance = board.distance
                    cameraFieldOfView =
                        board.projectionVersion >= 1
                        ? board.fieldOfView : 55
                    exactWhiteboardBoardIndex =
                        board.projectionVersion >= 1
                        ? board.boardIndex : -1
                    exactWhiteboardBoardId =
                        board.projectionVersion >= 1
                        ? board.id : ""
                    lastFocusedWhiteboardIndex = board.boardIndex
                    lastFocusedWhiteboardId = board.id
                }

                function whiteboardPlaneFocusEnabled() {
                    return !window.viewer.whiteboard.active
                        && !freeCamera
                }

                Timer {
                    id: freeCameraMovementTimer
                    interval: 16
                    repeat: true
                    onTriggered:
                        viewport.stepFreeCameraMovement(Date.now())
                }

                FrameAnimation {
                    running: viewport.viewRotationSmoothing
                             && window.visible && viewport.visible
                    onTriggered:
                        viewport.stepViewRotation(frameTime)
                }

                function finishWhiteboardImageExport(success) {
                    whiteboardExportTimer.stop()
                    whiteboardExportWatchdog.stop()
                    whiteboardPlaneView.forcedBoardIndex = -1
                    whiteboardPlaneView.exportMode = false
                    exportingWhiteboardImage = false
                    whiteboardImageExportUrl = ""
                    window.viewer.whiteboard.finishBoardImageExport(
                                success, true)
                }

                function exportWhiteboardBackground(index, fileUrl) {
                    if (exportingWhiteboardImage
                            || index < 0
                            || index >= window.viewer.whiteboard.boardCount) {
                        return false
                    }
                    const board = window.viewer.whiteboard.boards[index]
                    const path =
                            window.viewer.whiteboard.imageExportPath(fileUrl)
                    if (!board || !board.isCurrentMap
                            || path.length === 0
                            || !window.viewer.whiteboard.selectBoard(index)) {
                        return false
                    }
                    restoreWhiteboardView(board)
                    whiteboardImageExportUrl = fileUrl
                    whiteboardPlaneView.forcedBoardIndex = index
                    whiteboardPlaneView.exportMode = true
                    exportingWhiteboardImage = true
                    whiteboardExportTimer.restart()
                    return true
                }

                Timer {
                    id: whiteboardExportTimer
                    interval: 120
                    repeat: false
                    onTriggered: {
                        const path =
                                window.viewer.whiteboard.imageExportPath(
                                    viewport.whiteboardImageExportUrl)
                        if (path.length === 0) {
                            viewport.finishWhiteboardImageExport(false)
                            return
                        }
                        const started = viewport.grabToImage(
                            function(result) {
                                const saved = result !== null
                                        && window.viewer.whiteboard
                                               .saveBoardBackgroundImage(
                                                   result.image,
                                                   viewport
                                                       .whiteboardImageExportUrl)
                                viewport.finishWhiteboardImageExport(saved)
                            })
                        if (started) {
                            whiteboardExportWatchdog.restart()
                        } else {
                            viewport.finishWhiteboardImageExport(false)
                        }
                    }
                }

                Timer {
                    id: whiteboardExportWatchdog
                    interval: 10000
                    repeat: false
                    onTriggered:
                        viewport.finishWhiteboardImageExport(false)
                }

                // What a press at (x, y) grabs: a gizmo handle wins over the
                // see-through body of a box, volume or pose around it (seen
                // from inside or behind it, the handles lie within its
                // outline), but not over the map in front of both.
                // Boxes, shapes and car poses are edited while the Triggers
                // panel shows (a click picks one for editing, never the target's),
                // or the target's own with Edit in the Target panel.
                readonly property bool triggersEditing:
                    dockSpace.layout.revision >= 0 && dockSpace.layout.isShown("triggers")
                    || window.controller.targetTriggerEditing

                function editorPick(view, x, y) {
                    const bodies = ["select", "custom-select", "pose-select"]
                    let first = null
                    for (const result of window.framedPickAll(view, x, y)) {
                        const hit = result.objectHit
                        if (!hit)
                            continue
                        if (hit.targetIndex !== undefined && !triggersEditing)
                            continue
                        if (hit.targetIndex === undefined)
                            return first !== null ? first : hit   // in front of the rest
                        if (hit.editorKind && bodies.indexOf(hit.editorKind) < 0)
                            return hit
                        if (first === null)
                            first = hit
                    }
                    return first
                }

                // How far a drag of (dx, dy) pixels moves a target along a
                // world axis, in metres: the axis as the camera shows it at
                // origin (car, orbit or free camera alike); an axis pointing
                // at the camera takes the vertical drag.
                function axisDragAmount(origin, axis, dx, dy) {
                    const unit = axis === "x" ? Qt.vector3d(1, 0, 0)
                               : axis === "y" ? Qt.vector3d(0, 1, 0)
                               : Qt.vector3d(0, 0, 1)
                    const a = rasterMapView.mapFrom3DScene(origin)
                    const b = rasterMapView.mapFrom3DScene(origin.plus(unit))
                    let sx = b.x - a.x
                    let sy = b.y - a.y
                    let lengthSquared = sx * sx + sy * sy
                    if (!isFinite(lengthSquared) || lengthSquared < 1e-6) {
                        // no projection to go by (the 3D view not drawn):
                        // the orbit camera's angles, as before
                        const scale = orbitDistance / Math.max(200, Math.min(width, height))
                        const yaw = orbitYaw * Math.PI / 180
                        const pitch = orbitPitch * Math.PI / 180
                        if (axis === "x")
                            return (dx * Math.cos(yaw) - dy * Math.sin(yaw) * Math.sin(pitch)) * scale
                        if (axis === "y")
                            return -dy * Math.cos(pitch) * scale
                        return (-dx * Math.sin(yaw) - dy * Math.cos(yaw) * Math.sin(pitch)) * scale
                    }
                    if (!(lengthSquared >= 64)) {
                        // the axis seen nearly end-on: along its direction
                        // on screen if it has one (else the vertical drag),
                        // at the speed of a metre at that distance
                        const distance = viewCamera.scenePosition.minus(origin).length()
                        const perMetre = rasterMapView.height
                            / (2 * Math.max(0.5, distance)
                               * Math.tan(viewCamera.fieldOfView * Math.PI / 360))
                        const length = Math.sqrt(lengthSquared)
                        const ux = length > 1e-3 ? sx / length : 0
                        const uy = length > 1e-3 ? sy / length : -1
                        return (dx * ux + dy * uy) / Math.max(1, perMetre)
                    }
                    return (dx * sx + dy * sy) / lengthSquared
                }

                function customPlanePoint(x, y) {
                    const target =
                        window.targetController.customVolumeTargets.editedTarget
                    const view = rasterMapView
                    const ray = window.framedRay(view, x, y)
                    const nearPoint = ray.origin
                    const direction = ray.direction
                    let numerator = 0
                    let denominator = 0
                    if (target.plane === "xy") {
                        numerator = target.origin.z - nearPoint.z
                        denominator = direction.z
                    } else if (target.plane === "yz") {
                        numerator = target.origin.x - nearPoint.x
                        denominator = direction.x
                    } else {
                        numerator = target.origin.y - nearPoint.y
                        denominator = direction.y
                    }
                    if (Math.abs(denominator) < 0.000001)
                        return target.origin
                    const amount = numerator / denominator
                    return nearPoint.plus(direction.times(amount))
                }

                function beginCustomInteraction(kind, index, x, y) {
                    if (!targetMouseEditingAllowed
                        || window.targetController.customVolumeDrawing)
                        return false
                    cuboidDragX = x
                    cuboidDragY = y
                    customVertexDragIndex = index
                    customVertexDragActive = kind === "custom-vertex"
                    customDepthDragActive = kind === "custom-depth"
                    return customVertexDragActive
                           || customDepthDragActive
                }

                function updateCustomInteraction(x, y) {
                    if (!targetMouseEditingAllowed) return
                    if (customVertexDragActive) {
                        const point = customPlanePoint(x, y)
                        window.targetController.customVolumeTargets.setVertexWorld(
                            customVertexDragIndex,
                            point.x,
                            point.y,
                            point.z)
                    } else if (customDepthDragActive) {
                        const target =
                            window.targetController.customVolumeTargets.editedTarget
                        const dx = x - cuboidDragX
                        const dy = y - cuboidDragY
                        // the depth runs along the axis across the volume's plane
                        const axis = target.plane === "xy" ? "z"
                                   : target.plane === "yz" ? "x" : "y"
                        const amount = axisDragAmount(target.origin, axis, dx, dy)
                        window.targetController.customVolumeTargets
                              .resizeDepthSelected(amount)
                    }
                    cuboidDragX = x
                    cuboidDragY = y
                }

                function endCustomInteraction() {
                    customVertexDragActive = false
                    customDepthDragActive = false
                    customVertexDragIndex = -1
                }

                component CuboidEditorScene: Node {
                    id: cuboidScene
                    property bool interactive: false
                    property bool throughPass: false

                    Repeater3D {
                        model: window.targetController.cuboidTargets

                        delegate: Node {
                            id: cuboidRoot
                            objectName: "cuboidTargetRoot"

                            required property int index
                            required property string targetId
                            required property vector3d targetCenter
                            required property vector3d targetSize
                            required property quaternion targetRotation
                            required property bool targetSelected
                            readonly property int targetIndex: index
                            readonly property var layerStyle:
                                window.visualStyle("target:cuboid:" + targetId,
                                                   { color: "#55a7d8",
                                                     opacity: 0.3,
                                                     throughBlocks:
                                                         Preferences.drawTargetsThroughBlocks })
                            readonly property bool targetActive:
                                viewport.triggersEditing
                                && targetIndex === window.targetController.cuboidTargets.editedIndex
                            readonly property color shownColor: targetActive
                                ? Qt.lighter(layerStyle.color, 1.25) : layerStyle.color
                            position: targetCenter
                            rotation: targetRotation
                            visible: layerStyle.visible
                                     && (cuboidScene.throughPass
                                         ? layerStyle.throughBlocks
                                         : !layerStyle.throughBlocks)

                            Model {
                                objectName: "cuboidTargetModel"
                                property int targetIndex:
                                    cuboidRoot.targetIndex
                                property string editorKind: "select"
                                property string editorAxis: ""
                                source: "#Cube"
                                scale: Qt.vector3d(
                                    cuboidRoot.targetSize.x / 100,
                                    cuboidRoot.targetSize.y / 100,
                                    cuboidRoot.targetSize.z / 100)
                                pickable: cuboidScene.interactive
                                castsShadows: false
                                receivesShadows: false
                                materials: DefaultMaterial {
                                    lighting: DefaultMaterial.NoLighting
                                    diffuseColor: cuboidRoot.shownColor
                                    opacity: cuboidRoot.targetActive
                                        ? Math.min(1, cuboidRoot.layerStyle.opacity * 1.7)
                                        : cuboidRoot.layerStyle.opacity
                                    cullMode: Material.NoCulling
                                }
                            }
                            // as thick on screen near and far, never most of a thin box
                            BoxEdges {
                                size: cuboidRoot.targetSize
                                thickness: Math.min(
                                    0.0025 * viewCamera.scenePosition.minus(cuboidRoot.targetCenter).length(),
                                    0.1 * Math.min(size.x, size.y, size.z))
                                color: Qt.lighter(cuboidRoot.shownColor, 1.35)
                            }
                        }
                    }
                }

                component CustomVolumeEditorScene: Node {
                    id: customVolumeScene
                    property bool interactive: false
                    property bool throughPass: false

                    Repeater3D {
                        model:
                            window.targetController.customVolumeTargets.targets

                        delegate: Node {
                            id: customVolumeRoot

                            required property int index
                            required property var modelData
                            readonly property int targetIndex: index
                            readonly property var layerStyle:
                                window.visualStyle("target:custom:" + modelData.id,
                                                   { color: "#ca7ccc",
                                                     opacity: 0.14,
                                                     throughBlocks:
                                                         Preferences.drawTargetsThroughBlocks })
                            readonly property bool targetSelected:
                                modelData.selected
                            readonly property bool targetActive:
                                viewport.triggersEditing
                                && targetIndex === window.targetController.customVolumeTargets.editedIndex
                            visible: layerStyle.visible
                                     && (customVolumeScene.throughPass
                                         ? layerStyle.throughBlocks
                                         : !layerStyle.throughBlocks)

                            Model {
                                objectName: "customVolumeTargetModel"
                                property int targetIndex:
                                    customVolumeRoot.targetIndex
                                property string editorKind:
                                    "custom-select"
                                property int vertexIndex: -1
                                visible: window.viewer.loaded
                                geometry: customVolumeRoot.modelData.geometry
                                pickable: customVolumeScene.interactive
                                castsShadows: false
                                receivesShadows: false
                                materials: DefaultMaterial {
                                    lighting: DefaultMaterial.NoLighting
                                    diffuseColor: customVolumeRoot.targetActive
                                        ? Qt.lighter(customVolumeRoot.layerStyle.color, 1.25)
                                        : customVolumeRoot.layerStyle.color
                                    opacity: customVolumeRoot.targetActive
                                        ? Math.min(1, customVolumeRoot.layerStyle.opacity * 2.14)
                                        : customVolumeRoot.layerStyle.opacity
                                    cullMode: Material.NoCulling
                                }
                            }

                            Model {
                                objectName: "customVolumeDrawingPlane"
                                visible:
                                    window.viewer.loaded
                                    && customVolumeRoot.targetActive
                                    && window.targetController.customVolumeDrawing
                                position: customVolumeRoot.modelData.origin
                                source: "#Cube"
                                scale:
                                    customVolumeRoot.modelData.plane === "xy"
                                    ? Qt.vector3d(0.5, 0.5, 0.002)
                                    : customVolumeRoot.modelData.plane
                                      === "yz"
                                      ? Qt.vector3d(0.002, 0.5, 0.5)
                                      : Qt.vector3d(0.5, 0.002, 0.5)
                                materials: DefaultMaterial {
                                    lighting: DefaultMaterial.NoLighting
                                    diffuseColor: "#e6b75d"
                                    opacity: 0.1
                                    cullMode: Material.NoCulling
                                }
                            }

                            Node {
                                visible:
                                    window.viewer.loaded
                                    && customVolumeRoot.targetActive
                                    && !window.targetController
                                              .customVolumeDrawing

                                Model {
                                    objectName:
                                        "customVolumePlaneChoiceXY"
                                    property int targetIndex:
                                        customVolumeRoot.targetIndex
                                    property string editorKind:
                                        "custom-plane"
                                    property string planeChoice: "xy"
                                    property int vertexIndex: -1
                                    position:
                                        customVolumeRoot.modelData.origin
                                        .plus(Qt.vector3d(-6, 3, 0))
                                    source: "#Cube"
                                    scale: Qt.vector3d(
                                        0.04, 0.04, 0.002)
                                    pickable:
                                        customVolumeScene.interactive
                                    materials: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        diffuseColor: "#e36d6d"
                                        opacity: 0.22
                                    }
                                }
                                Model {
                                    objectName:
                                        "customVolumePlaneChoiceXZ"
                                    property int targetIndex:
                                        customVolumeRoot.targetIndex
                                    property string editorKind:
                                        "custom-plane"
                                    property string planeChoice: "xz"
                                    property int vertexIndex: -1
                                    position:
                                        customVolumeRoot.modelData.origin
                                        .plus(Qt.vector3d(0, 0, 0))
                                    source: "#Cube"
                                    scale: Qt.vector3d(
                                        0.04, 0.002, 0.04)
                                    pickable:
                                        customVolumeScene.interactive
                                    materials: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        diffuseColor: "#6ed47b"
                                        opacity: 0.22
                                    }
                                }
                                Model {
                                    objectName:
                                        "customVolumePlaneChoiceYZ"
                                    property int targetIndex:
                                        customVolumeRoot.targetIndex
                                    property string editorKind:
                                        "custom-plane"
                                    property string planeChoice: "yz"
                                    property int vertexIndex: -1
                                    position:
                                        customVolumeRoot.modelData.origin
                                        .plus(Qt.vector3d(6, 3, 0))
                                    source: "#Cube"
                                    scale: Qt.vector3d(
                                        0.002, 0.04, 0.04)
                                    pickable:
                                        customVolumeScene.interactive
                                    materials: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        diffuseColor: "#669cf0"
                                        opacity: 0.22
                                    }
                                }
                            }

                            Repeater3D {
                                model:
                                    customVolumeRoot.modelData.vertices

                                delegate: Model {
                                    required property var modelData
                                    property int targetIndex:
                                        customVolumeRoot.targetIndex
                                    property string editorKind:
                                        "custom-vertex"
                                    property int vertexIndex:
                                        modelData.index
                                    visible:
                                        window.viewer.loaded
                                        && customVolumeRoot.targetActive
                                    position: modelData.world
                                    source: "#Sphere"
                                    scale: Qt.vector3d(
                                        Math.max(
                                            0.004,
                                            viewport.orbitDistance
                                            * 0.00016),
                                        Math.max(
                                            0.004,
                                            viewport.orbitDistance
                                            * 0.00016),
                                        Math.max(
                                            0.004,
                                            viewport.orbitDistance
                                            * 0.00016))
                                    pickable:
                                        customVolumeScene.interactive
                                    materials: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        diffuseColor: "#ffd06a"
                                    }
                                }
                            }

                            Model {
                                objectName: "customVolumeDepthHandle"
                                property int targetIndex:
                                    customVolumeRoot.targetIndex
                                property string editorKind: "custom-depth"
                                property int vertexIndex: -1
                                visible:
                                    window.viewer.loaded
                                    && customVolumeRoot.targetActive
                                    && !window.targetController.customVolumeDrawing
                                position:
                                    customVolumeRoot.modelData.depthHandle
                                source: "#Cube"
                                scale: Qt.vector3d(
                                    Math.max(
                                        0.005,
                                        viewport.orbitDistance
                                        * 0.0002),
                                    Math.max(
                                        0.005,
                                        viewport.orbitDistance
                                        * 0.0002),
                                    Math.max(
                                        0.005,
                                        viewport.orbitDistance
                                        * 0.0002))
                                pickable: customVolumeScene.interactive
                                materials: DefaultMaterial {
                                    lighting: DefaultMaterial.NoLighting
                                    diffuseColor: "#fff0a6"
                                }
                            }
                        }
                    }
                }

                // Chassis-local geometry exported by a newer render module. Keep the
                // physical run pose, styles and camera visibility of the owning node.
                component SimplifiedGameCar: Repeater3D {
                    id: gameCar
                    objectName: "simplifiedGameCar"
                    required property var layerStyle
                    property bool throughBlocks: false
                    // The render module has the race's own car only; another
                    // one that the map put there shows as its shapes.
                    property int carNumber: 0
                    property vector3d size: Qt.vector3d(1, 1, 1)
                    readonly property bool shown: window.simplifiedCarShown && carNumber === 0
                    readonly property var shapes: shown ? [] : window.viewer.carShapes(window.viewer.cars[carNumber] ?? [], size)
                    model: shown ? flatMap.vehicleMeshes : []
                    delegate: Model {
                        required property var modelData
                        objectName: "simplifiedGameCarModel"
                        scale: gameCar.size
                        geometry: modelData.geometry
                        castsShadows: false
                        receivesShadows: false
                        materials: PrincipledMaterial {
                            readonly property bool transparent: modelData.translucent || gameCar.layerStyle.opacity < 1
                            lighting: PrincipledMaterial.NoLighting
                            vertexColorsEnabled: true
                            baseColor: gameCar.layerStyle.color
                            opacity: gameCar.layerStyle.opacity
                            alphaMode: transparent ? PrincipledMaterial.Blend : PrincipledMaterial.Opaque
                            depthDrawMode: transparent ? Material.NeverDepthDraw : Material.OpaqueOnlyDepthDraw
                            cullMode: gameCar.throughBlocks || modelData.doubleSided
                                      ? Material.NoCulling : Material.BackFaceCulling
                        }
                    }
                }

                // Every restart's latest improvement car, drawn with one
                // instanced call per render mode however many restarts.
                component ImprovementCars: Node {
                    id: improvementCarsNode
                    readonly property var layerStyle:
                        window.visualStyle("car:improvements",
                                           { color: "#ffffff", opacity: 1 })

                    // Instance transforms do not participate in Qt's sort against the map.
                    // Clip each fragment on the water's plane: far-side pieces
                    // blend before the surface; near-side pieces after it.
                    readonly property bool layered: visible && window.renderMode === "simplified"
                        && !layerStyle.throughBlocks && Number.isFinite(flatMap.waterY)
                    Repeater3D {
                        model: improvementCarsNode.layered ? 2 : 0
                        delegate: Model {
                            required property int index
                            property bool nearSide: index === 1
                            objectName: nearSide ? "nearSurfaceRestartCars" : "farSurfaceRestartCars"
                            geometry: window.viewer.ellipsoidFilledGeometry
                            instancing: window.viewer.improvementCars
                            castsShadows: false
                            receivesShadows: false
                            // This is a blend-order key, not a depth-buffer offset.
                            depthBias: nearSide ? -1000000 : 1000000
                            materials: CustomMaterial {
                                shadingMode: CustomMaterial.Shaded
                                cullMode: Material.BackFaceCulling
                                sourceBlend: CustomMaterial.SrcAlpha
                                destinationBlend: CustomMaterial.OneMinusSrcAlpha
                                depthDrawMode: Material.NeverDepthDraw
                                property color layerColor: improvementCarsNode.layerStyle.color
                                property real layerOpacity: improvementCarsNode.layerStyle.opacity
                                property real surfaceY: flatMap.waterY
                                property real side: (viewport.sceneCameraPosition.y >= surfaceY ? 1 : -1)
                                property bool drawNear: nearSide
                                vertexShader: "qrc:/materials/restart_layer.vert"
                                fragmentShader: "qrc:/materials/restart_layer.frag"
                            }
                        }
                    }
                    Model {
                        objectName: "improvementCarsFilledModel"
                        visible: window.renderMode !== "wireframe" && !improvementCarsNode.layered
                        geometry: window.viewer.ellipsoidFilledGeometry
                        instancing: window.viewer.improvementCars
                        castsShadows: false
                        receivesShadows: false
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            vertexColorsEnabled: true
                            diffuseColor: improvementCarsNode.layerStyle.color
                            opacity: improvementCarsNode.layerStyle.opacity
                            cullMode: Material.BackFaceCulling
                        }
                    }

                    Model {
                        objectName: "improvementCarsWireModel"
                        visible: window.renderMode === "wireframe"
                        geometry: window.viewer.ellipsoidWireGeometry
                        instancing: window.viewer.improvementCars
                        castsShadows: false
                        receivesShadows: false
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            vertexColorsEnabled: true
                            diffuseColor: improvementCarsNode.layerStyle.color
                            opacity: improvementCarsNode.layerStyle.opacity
                            cullMode: Material.NoCulling
                        }
                    }
                }

                component PoseTargetEditorScene: Node {
                    id: poseScene
                    property bool interactive: false
                    property bool throughPass: false

                    Repeater3D {
                        model: window.targetController.poseTargets.targets

                        delegate: Node {
                            id: poseRoot

                            required property int index
                            required property var modelData
                            readonly property int targetIndex: index
                            readonly property var layerStyle:
                                window.visualStyle("target:pose:" + modelData.id,
                                                   { color: "#65a7d8",
                                                     opacity: 0.36,
                                                     throughBlocks:
                                                         Preferences.drawTargetsThroughBlocks })
                            readonly property bool targetActive:
                                viewport.triggersEditing
                                && targetIndex === window.targetController.poseTargets.editedIndex
                            position: modelData.position
                            visible: window.viewer.loaded
                                     && layerStyle.visible
                                     && (poseScene.throughPass
                                         ? layerStyle.throughBlocks
                                         : !layerStyle.throughBlocks)

                            Node {
                                rotation: poseRoot.modelData.rotation

                                Repeater3D {
                                    model: window.viewer.carEllipsoids.length

                                    delegate: Node {
                                        required property int index
                                        readonly property var ellipsoid:
                                            window.viewer.carEllipsoids[index]

                                        position: ellipsoid.position
                                        rotation: ellipsoid.rotation
                                        scale: ellipsoid.radii

                                        Model {
                                            objectName:
                                                "poseTargetCarModel"
                                            property int targetIndex:
                                                poseRoot.targetIndex
                                            property string editorKind:
                                                "pose-select"
                                            property string editorAxis: ""
                                            geometry:
                                                window.viewer
                                                      .ellipsoidFilledGeometry
                                            pickable:
                                                poseScene.interactive
                                            castsShadows: false
                                            receivesShadows: false
                                            materials: DefaultMaterial {
                                                lighting:
                                                    DefaultMaterial
                                                    .NoLighting
                                                diffuseColor: poseRoot.targetActive
                                                    ? Qt.lighter(poseRoot.layerStyle.color, 1.25)
                                                    : poseRoot.layerStyle.color
                                                opacity: poseRoot.targetActive
                                                    ? Math.min(1, poseRoot.layerStyle.opacity * 2.28)
                                                    : poseRoot.layerStyle.opacity
                                                // A closed translucent hull shows one surface.
                                                // Blending its back faces too adds false bands
                                                // where map geometry cuts the rear surface.
                                                cullMode:
                                                    Material.BackFaceCulling
                                            }
                                        }
                                    }
                                }
                            }

                        }
                    }
                }

                // The race view as the render module draws it, behind the
                // 3D view (whose map meshes show the same image).
                RenderModuleView {
                    id: moduleRenderView
                    objectName: "moduleRenderView"
                    anchors.fill: parent
                    z: -1
                    // Shows nothing until its first frame.
                    visible: window.renderMode === "module"
                    active: window.renderMode === "module" && viewport.visible
                            && window.viewer.loaded
                    packsDirectory: window.viewer.loadedPacksDirectory
                    mapPath: window.viewer.mapFile
                    mapWorld: window.viewer.mapWorld
                    recordedFrames: window.viewer.recordedFrames
                    // another replay of the map, or a tab on a map still
                    // loaded, loads nothing
                    mapKey: window.viewer.loadedLookKey
                    keptMapKeys: window.tabs.mapLookKeys
                    viewer: window.viewer
                    raceTimeMs: window.viewer.presentationTimeMs
                    showCar: window.moduleGameCar
                    showTrackWireframe: window.nativeWireframe && window.texturedWireframe
                    // The 3D view's map meshes show this frame: draw them
                    // again with it.
                    onFrameChanged: rasterMapView.update()
                    cameraPosition: viewCamera.scenePosition
                    cameraTarget: viewCamera.scenePosition.plus(viewCamera.forward)
                    cameraUp: viewCamera.up
                    fieldOfView: viewCamera.fieldOfView
                    clipNear: viewCamera.clipNear
                    clipFar: viewCamera.clipFar
                    framing: window.framedRect
                }

                View3D {
                    id: rasterMapView
                    objectName: "rasterMapView"
                    anchors.fill: parent
                    camera: viewCamera

                    environment: SceneEnvironment {
                        objectName: "mapEnvironment"
                        // The module's image shows behind the map; the
                        // wireframe's colours on a dark ground, as they are.
                        backgroundMode: window.moduleMapShown
                                        ? SceneEnvironment.Transparent
                                        : window.renderMode === "wireframe"
                                          ? SceneEnvironment.Color
                                          : SceneEnvironment.SkyBox
                        clearColor: "#0b1016"
                        antialiasingMode: SceneEnvironment.MSAA
                        antialiasingQuality: SceneEnvironment.Medium
                        tonemapMode: window.renderMode === "wireframe"
                                     ? SceneEnvironment.TonemapModeNone
                                     : SceneEnvironment.TonemapModeAces
                        probeExposure: 1.0
                        skyboxBlurAmount: 0.0
                        specularAAEnabled: true

                        lightProbe: Texture {
                            objectName: "daySkyTexture"
                            source: "qrc:/environment/day_sky.png"
                            mappingMode: Texture.LightProbe
                            generateMipmaps: true
                        }
                    }

                    Node {
                        position: viewport.carCameraActive
                                  ? window.viewer.carCameraPosition
                                  : viewport.freeCamera
                                    ? viewport.freeCameraPosition
                                    : viewport.cameraTarget
                        rotation: viewport.carCameraActive
                                  ? window.viewer.carCameraRotation
                                  : Qt.quaternion(1, 0, 0, 0)

                        Node {
                            eulerRotation.x: viewport.carCameraActive
                                             ? 0 : viewport.orbitPitch
                            eulerRotation.y: viewport.carCameraActive
                                             ? 0 : viewport.orbitYaw

                            CustomCamera {
                                id: viewCamera
                                objectName: "viewCamera"
                                readonly property real clipDistance:
                                    viewport.carCameraActive
                                    ? window.viewer.carCameraPosition
                                            .minus(window.viewer
                                                   .carCameraTarget)
                                            .length()
                                    : viewport.freeCamera ? 0 : viewport.orbitDistance
                                readonly property var dynamicClipPlanes:
                                    window.viewer.cameraClipPlanes(
                                        scenePosition, clipDistance)

                                z: viewport.carCameraActive
                                   || viewport.freeCamera
                                   ? 0 : viewport.orbitDistance
                                property real clipNear: dynamicClipPlanes.x
                                property real clipFar: dynamicClipPlanes.y
                                // Vertical, over the framed part of the view.
                                property real fieldOfView: viewport.carCameraActive
                                    ? window.viewer.carCameraFieldOfView
                                    : viewport.freeCamera ? viewport.freeCameraFieldOfView
                                    : viewport.cameraFieldOfView
                                projection: window.framedProjection(
                                    fieldOfView, clipNear, clipFar)
                            }
                        }
                    }

                    DirectionalLight {
                        objectName: "mainMapLight"
                        eulerRotation.x: -52
                        eulerRotation.y: -32
                        brightness: 1.2
                        color: "#fff3d7"
                        castsShadow: false
                    }

                    DirectionalLight {
                        objectName: "fillMapLight"
                        eulerRotation.x: -20
                        eulerRotation.y: 145
                        brightness: 0.35
                        color: "#b9dbf2"
                        castsShadow: false
                    }

                    CustomMaterial {
                        id: moduleScreenMaterial
                        objectName: "moduleScreenMaterial"
                        shadingMode: CustomMaterial.Unshaded
                        cullMode: Material.NoCulling
                        fragmentShader: "qrc:/materials/module_screen.frag"
                        property TextureInput moduleImage: TextureInput {
                            texture: Texture {
                                sourceItem: moduleRenderView
                            }
                        }
                        property size viewSize: moduleRenderView.frameSize
                        // Where the view sits in the module's image.
                        property vector2d moduleImageSize: Qt.vector2d(
                            moduleRenderView.imageSize.width,
                            moduleRenderView.imageSize.height)
                        property vector2d moduleImageOrigin: Qt.vector2d(
                            moduleRenderView.imageOrigin.x,
                            moduleRenderView.imageOrigin.y)
                    }

                    // Simplified: the map in its textures' colours, under a
                    // fixed light (the render module's flat map). Under
                    // In-game it carries In-game's image (the depth that puts
                    // runs and targets behind the map), and stands in until
                    // In-game's first frame.
                    FlatMap {
                        id: flatMap
                        objectName: "flatMapData"
                        packsDirectory: window.viewer.loadedPacksDirectory
                        mapPath: window.viewer.mapFile
                        mapWorld: window.viewer.mapWorld
                        recordedFrames: window.viewer.recordedFrames
                        raceTimeMs: window.viewer.presentationTimeMs
                        mapKey: window.viewer.loadedLookKey
                        keptMapKeys: window.tabs.mapLookKeys
                        active: window.flatMapShown && window.viewer.loaded
                    }

                    Repeater3D {
                        model: flatMap.meshes

                        delegate: Model {
                            required property var modelData
                            objectName: "flatMapModel"
                            visible: window.viewer.loaded && window.flatMapShown
                            geometry: modelData.geometry
                            // (a block that moves)
                            position: modelData.motion ? modelData.motion.position : Qt.vector3d(0, 0, 0)
                            rotation: modelData.motion ? modelData.motion.rotation : Qt.quaternion(1, 0, 0, 0)
                            castsShadows: false
                            receivesShadows: false
                            materials: window.moduleMapShown ? [moduleScreenMaterial] : [flatMaterial]
                            property PrincipledMaterial flatMaterial: PrincipledMaterial {
                                lighting: PrincipledMaterial.NoLighting
                                vertexColorsEnabled: true
                                // as the game: one side of most surfaces
                                cullMode: modelData.doubleSided
                                          ? Material.NoCulling
                                          : Material.BackFaceCulling
                                alphaMode: modelData.translucent
                                           ? PrincipledMaterial.Blend
                                           : PrincipledMaterial.Opaque
                                depthDrawMode: modelData.translucent
                                               ? Material.NeverDepthDraw
                                               : Material.OpaqueOnlyDepthDraw
                            }
                        }
                    }

                    CuboidEditorScene {
                        objectName: "rasterCuboidEditorScene"
                        interactive: viewport.targetMouseEditingAllowed
                    }

                    CustomVolumeEditorScene {
                        objectName: "rasterCustomVolumeEditorScene"
                        interactive: viewport.targetMouseEditingAllowed
                    }

                    PoseTargetEditorScene {
                        objectName: "rasterPoseTargetEditorScene"
                        interactive: viewport.targetMouseEditingAllowed
                    }

                    Model {
                        id: trackFilledModel
                        objectName: "trackFilledModel"
                        visible: window.viewer.loaded
                                 && (window.renderMode === "neutral"
                                     || window.renderMode === "collision"
                                     || window.renderMode ===
                                        "material-debug"
                                     || (window.flatMapShown
                                         && flatMap.error.length > 0))
                        geometry: window.viewer.loaded
                                  ? window.viewer.trackFilledGeometry
                                  : null
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            vertexColorsEnabled: true
                            diffuseColor: window.renderMode === "neutral"
                                          ? "#aeb3af" : "white"
                            cullMode: Material.BackFaceCulling
                        }
                    }

                    // The same of the blocks that move, where they are now.
                    Repeater3D {
                        model: window.viewer.movingTrackParts

                        delegate: Node {
                            required property var modelData
                            objectName: "movingTrackPart"
                            position: modelData.place.position
                            rotation: modelData.place.rotation

                            Model {
                                visible: trackFilledModel.visible
                                geometry: modelData.filled
                                materials: trackFilledModel.materials
                            }
                            Model {
                                visible: trackWireModel.visible || texturedWireModel.visible
                                geometry: modelData.wire
                                castsShadows: false
                                receivesShadows: false
                                materials: trackWireModel.visible ? trackWireModel.materials : texturedWireModel.materials
                            }
                        }
                    }

                    // each edge in the colours of its ends: how many triangles meet there
                    // (In-game draws the same wire: moduleRenderView)
                    Binding {
                        target: window.viewer
                        property: "wireframeShown"
                        value: window.renderMode === "wireframe" || (window.flatMapShown && window.texturedWireframe)
                    }
                    Binding {
                        target: window.viewer
                        property: "stadiumSphereShown"
                        value: Preferences.stadiumSphere
                    }
                    Model {
                        id: trackWireModel
                        objectName: "trackWireModel"
                        visible: window.viewer.loaded
                                 && window.renderMode === "wireframe"
                        geometry: window.viewer.loaded
                                  ? window.viewer.trackWireGeometry
                                  : null
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            vertexColorsEnabled: true
                            diffuseColor: "white"
                            lineWidth: 2
                            cullMode: Material.NoCulling
                        }
                    }

                    Model {
                        id: texturedWireModel
                        objectName: "texturedTrackWireModel"
                        visible: window.viewer.loaded && window.texturedWireframeShown
                        geometry: visible ? window.viewer.trackWireGeometry : null
                        // Move along each camera ray, not across the image.
                        // A tiny pull stops coplanar collision edges from
                        // flickering against the textured depth surface.
                        readonly property real pull: 0.00018
                        position: visible ? viewport.sceneCameraPosition.times(pull) : Qt.vector3d(0, 0, 0)
                        scale: Qt.vector3d(1 - pull, 1 - pull, 1 - pull)
                        castsShadows: false
                        receivesShadows: false
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            vertexColorsEnabled: true
                            diffuseColor: "white"
                            opacity: 0.82
                            lineWidth: 1
                            cullMode: Material.NoCulling
                            depthDrawMode: Material.NeverDepthDraw
                        }
                    }

                    Repeater3D {
                        id: sceneTrajectoryRows
                        objectName: "sceneTrajectoryRows"
                        // The live improvement's name/number changes for every best.
                        // Replacing a QVariantList model destroys every 3D delegate.
                        // Keep the slots; their bindings still follow each current row.
                        readonly property var pathRows: window.viewer.trajectoryPaths
                        model: pathRows.length

                        delegate: TrajectoryPathModel {
                            required property int index
                            raceViewer: window.viewer
                            pathRow: sceneTrajectoryRows.pathRows[index] ?? ({})
                            layerStyle:
                                window.visualStyle(pathRow.visualId,
                                                   { color: pathRow.color,
                                                     opacity: pathRow.opacity,
                                                     width: 3 })

                            objectName: "trajectoryPathModel"
                            visible: window.viewer.loaded
                                     && (pathRow.visible ?? true)
                                     && layerStyle.visible
                                     && !layerStyle.throughBlocks
                        }
                    }

                    Repeater3D {
                        model: graphicsInspector.timeWindows
                        delegate: Model {
                            required property var modelData
                            readonly property var layerStyle:
                                window.visualStyle(modelData.id,
                                                   { color: modelData.color,
                                                     width: modelData.width,
                                                     opacity: modelData.opacity,
                                                     throughBlocks: true })
                            readonly property var runs: window.viewer.runOptions
                            readonly property var timeRange:
                                window.overlayWindowRange(modelData.id)
                            objectName: "occludedTimeWindowModel"
                            visible: layerStyle.visible
                                     && !layerStyle.throughBlocks
                            geometry: runs.length > 0
                                ? window.viewer.timeRangeGeometry(
                                    modelData.id, modelData.runId,
                                    timeRange[0], timeRange[1],
                                    layerStyle.linePattern === "dash")
                                : null
                            castsShadows: false
                            receivesShadows: false
                            materials: DefaultMaterial {
                                lighting: DefaultMaterial.NoLighting
                                diffuseColor: layerStyle.color
                                opacity: layerStyle.opacity
                                lineWidth: layerStyle.width
                            }
                        }
                    }

                    Repeater3D {
                        model: graphicsInspector.timeWindows
                        delegate: Node {
                            id: windowEndpoints
                            required property var modelData
                            readonly property var layerStyle:
                                window.visualStyle(modelData.id,
                                                   { color: modelData.color,
                                                     opacity: modelData.opacity,
                                                     throughBlocks: true })
                            readonly property var timeRange:
                                window.overlayWindowRange(modelData.id)
                            visible: layerStyle.visible
                                     && !layerStyle.throughBlocks
                            Repeater3D {
                                model: windowEndpoints.timeRange
                                delegate: Model {
                                    required property var modelData
                                    readonly property var sample:
                                        evaluationOverlay.sampleAt(
                                            Number(modelData))
                                    visible: sample !== null
                                    position: sample ? sample.position
                                                     : Qt.vector3d(0, 0, 0)
                                    source: "#Sphere"
                                    scale: Qt.vector3d(0.004, 0.004, 0.004)
                                    materials: DefaultMaterial {
                                        lighting: DefaultMaterial.NoLighting
                                        diffuseColor:
                                            windowEndpoints.layerStyle.color
                                        opacity:
                                            windowEndpoints.layerStyle.opacity
                                    }
                                }
                            }
                        }
                    }

                    Model {
                        objectName: "occludedHorizonMarker"
                        readonly property var sample:
                            evaluationOverlay.sampleAt(
                                evaluationOverlay.horizonTime())
                        readonly property var layerStyle:
                            evaluationOverlay.horizonStyle
                        visible: window.viewer.loaded && sample
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        position: sample ? sample.position
                                         : Qt.vector3d(0, 0, 0)
                        source: "#Sphere"
                        scale: Qt.vector3d(0.005, 0.005, 0.005)
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                        }
                    }

                    Model {
                        objectName: "occludedEvaluationEventMarker"
                        readonly property var event:
                            window.targetController.evaluationTargetId === "stunt-points"
                            ? evaluationOverlay.sampleAt(
                                evaluationOverlay.stuntTime())
                            : evaluationOverlay.summary.event
                        readonly property var layerStyle:
                            evaluationOverlay.eventStyle
                        visible: window.viewer.loaded && !!event
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        position: event ? event.position
                                        : Qt.vector3d(0, 0, 0)
                        source: "#Sphere"
                        scale: Qt.vector3d(0.006, 0.006, 0.006)
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                        }
                    }

                    Model {
                        objectName: "occludedPointTargetMarker"
                        readonly property var layerStyle:
                            evaluationOverlay.pointStyle
                        visible: window.viewer.loaded
                                 && evaluationOverlay.showsPoint
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        position: evaluationOverlay.pointTarget()
                        source: "#Sphere"
                        scale: Qt.vector3d(0.007, 0.007, 0.007)
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                        }
                    }

                    Model {
                        objectName: "occludedPointTargetLine"
                        readonly property var layerStyle:
                            evaluationOverlay.pointStyle
                        visible: window.viewer.loaded
                                 && window.targetController.evaluationTargetId
                                    === "point-target"
                                 && !!evaluationOverlay.summary.event
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        geometry: visible
                            ? window.viewer.visualLineGeometry(
                                "target:point",
                                [evaluationOverlay.summary.event.position,
                                 evaluationOverlay.pointTarget()], false)
                            : null
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                            lineWidth: parent.layerStyle.width
                        }
                    }

                    Model {
                        objectName: "occludedVelocityDirection"
                        readonly property var layerStyle:
                            evaluationOverlay.velocityStyle
                        readonly property var direction:
                            evaluationOverlay.directionFrom(start)
                        readonly property real length:
                            Math.max(4, window.viewer.carVelocity.length())
                        readonly property var start:
                            window.viewer.carPosition
                        readonly property var end:
                            Qt.vector3d(start.x + direction.x * length,
                                        start.y + direction.y * length,
                                        start.z + direction.z * length)
                        visible: window.viewer.loaded
                                 && evaluationOverlay.showsVelocityDirection
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        geometry: visible
                            ? window.viewer.visualLineGeometry(
                                "target:velocity", [start, end], false)
                            : null
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                            lineWidth: parent.layerStyle.width
                        }
                    }

                    Model {
                        objectName: "occludedConditionPlane"
                        readonly property var layerStyle:
                            evaluationOverlay.conditionStyle
                        readonly property var corners:
                            evaluationOverlay.conditionPlaneCorners()
                        visible: window.viewer.loaded
                                 && corners.length === 4
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                        geometry: visible
                            ? window.viewer.visualLineGeometry(
                                "condition:threshold", corners, true)
                            : null
                        materials: DefaultMaterial {
                            lighting: DefaultMaterial.NoLighting
                            diffuseColor: parent.layerStyle.color
                            opacity: parent.layerStyle.opacity
                            lineWidth: parent.layerStyle.width
                        }
                    }

                    Repeater3D {
                        model: window.viewer.runCount

                        delegate: Node {
                            id: runCarRoot

                            required property int index
                            readonly property var runPose:
                                window.viewer.runPoses[index]
                            readonly property int runIndex: index
                            readonly property var layerStyle:
                                window.visualStyle("car:" + (runPose?.styleId ?? ""),
                                                   { color: window.runColor(runPose?.colorIndex ?? index),
                                                     opacity: 1 })

                            objectName: "runCarRoot"
                            // runPose is briefly missing while runs change.
                            visible: !!runPose
                                     && !runPose.selected
                                     && !runPose.hidden
                                     && layerStyle.visible
                                     && !layerStyle.throughBlocks
                            position: runPose ? runPose.position : Qt.vector3d(0, 0, 0)
                            rotation: runPose ? runPose.rotation : Qt.quaternion(1, 0, 0, 0)

                            SimplifiedGameCar {
                                id: runCarRootModel
                                layerStyle: runCarRoot.layerStyle
                                carNumber: runPose?.carNumber ?? 0
                                size: runPose?.carSize ?? Qt.vector3d(1, 1, 1)
                            }

                            Repeater3D {
                                model: runCarRootModel.shapes.length

                                delegate: Node {
                                    required property int index
                                    readonly property var ellipsoid:
                                        runCarRootModel.shapes[index]

                                    objectName: "runCarEllipsoidNode"
                                    position: ellipsoid.position
                                    rotation: ellipsoid.rotation
                                    scale: ellipsoid.radii

                                    Model {
                                        objectName: "runCarFilledModel"
                                        visible: window.renderMode !==
                                                 "wireframe"
                                        geometry: window.viewer
                                            .ellipsoidFilledGeometries[
                                                (runCarRoot.runPose?.colorIndex ?? runCarRoot.runIndex) %
                                                window.viewer
                                                    .ellipsoidFilledGeometries
                                                    .length]
                                        materials: DefaultMaterial {
                                            objectName: "runCarFilledMaterial"
                                            lighting:
                                                DefaultMaterial.NoLighting
                                            vertexColorsEnabled: true
                                            diffuseColor: runCarRoot.layerStyle.color
                                            opacity: runCarRoot.layerStyle.opacity
                                            cullMode:
                                                Material.BackFaceCulling
                                        }
                                    }

                                    Model {
                                        objectName: "runCarWireModel"
                                        visible: window.renderMode ===
                                                 "wireframe"
                                        geometry:
                                            window.viewer.ellipsoidWireGeometry
                                        materials: DefaultMaterial {
                                            lighting:
                                                DefaultMaterial.NoLighting
                                            diffuseColor: runCarRoot.layerStyle.color
                                            opacity: runCarRoot.layerStyle.opacity
                                            cullMode: Material.NoCulling
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Node {
                        id: selectedRunCarRoot
                        readonly property var layerStyle:
                            window.visualStyle(
                                "car:" + window.viewer.selectedRunStyleId,
                                { color: window.runColor(
                                    window.viewer.selectedRunColorIndex),
                                  opacity: 1 })

                        objectName: "selectedRunCarRoot"
                        // Under In-game, which draws this car itself, the
                        // model carries In-game's image: it looks the same
                        // and puts what is behind the car behind it.
                        visible: window.viewer.loaded
                                 && window.viewer.runCount > 0
                                 && (window.moduleCarShown
                                     || (layerStyle.visible && !layerStyle.throughBlocks))
                                 && !(viewport.carCameraActive
                                      && window.viewer.hideSelectedCar)
                        position: window.viewer.carPosition
                        rotation: window.viewer.carRotation

                        SimplifiedGameCar {
                            id: selectedRunCarRootModel
                            layerStyle: selectedRunCarRoot.layerStyle
                            carNumber: window.viewer.carNumber
                            size: window.viewer.carSize
                        }

                        Repeater3D {
                            objectName: "selectedRunCarEllipsoids"
                            model: selectedRunCarRootModel.shapes.length

                            delegate: Node {
                                required property int index
                                readonly property var ellipsoid:
                                    selectedRunCarRootModel.shapes[index]

                                objectName: "selectedRunCarEllipsoidNode"
                                position: ellipsoid.position
                                rotation: ellipsoid.rotation
                                scale: ellipsoid.radii

                                Model {
                                    objectName: "selectedRunCarFilledModel"
                                    visible: window.renderMode !==
                                             "wireframe"
                                    geometry: window.viewer
                                        .selectedEllipsoidFilledGeometry
                                    materials: window.moduleCarShown ? [moduleScreenMaterial] : [carMaterial]
                                    property DefaultMaterial carMaterial: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        vertexColorsEnabled: true
                                        diffuseColor: selectedRunCarRoot.layerStyle.color
                                        opacity: selectedRunCarRoot.layerStyle.opacity
                                        cullMode:
                                            Material.BackFaceCulling
                                    }
                                }

                                Model {
                                    objectName: "selectedRunCarWireModel"
                                    visible: window.renderMode ===
                                             "wireframe"
                                    geometry:
                                        window.viewer
                                            .ellipsoidWireGeometry
                                    materials: DefaultMaterial {
                                        lighting:
                                            DefaultMaterial.NoLighting
                                        diffuseColor: selectedRunCarRoot.layerStyle.color
                                        opacity: selectedRunCarRoot.layerStyle.opacity
                                        cullMode: Material.NoCulling
                                    }
                                }
                            }
                        }
                    }
                    ImprovementCars {
                        objectName: "improvementCarsRoot"
                        visible: window.viewer.loaded
                                 && window.viewer.improvementCarCount > 0
                                 && layerStyle.visible
                                 && !layerStyle.throughBlocks
                    }
                }

                // Runs, paths and targets drawn through the map (Graphics:
                // X-ray), over the map's view.
                View3D {
                    id: throughBlocksOverlay
                    objectName: "throughBlocksOverlay"
                    anchors.fill: parent
                    z: 1.5
                    camera: throughBlocksCamera
                    visible: window.viewer.loaded && graphicsInspector.anyThroughBlocks

                    environment: SceneEnvironment {
                        backgroundMode: SceneEnvironment.Transparent
                        antialiasingMode: SceneEnvironment.MSAA
                        antialiasingQuality: SceneEnvironment.Medium
                    }

                    Node {
                        position: viewport.carCameraActive
                                  ? window.viewer.carCameraPosition
                                  : viewport.freeCamera
                                    ? viewport.freeCameraPosition
                                    : viewport.cameraTarget
                        rotation: viewport.carCameraActive
                                  ? window.viewer.carCameraRotation
                                  : Qt.quaternion(1, 0, 0, 0)

                        Node {
                            eulerRotation.x: viewport.carCameraActive
                                             ? 0 : viewport.orbitPitch
                            eulerRotation.y: viewport.carCameraActive
                                             ? 0 : viewport.orbitYaw

                            CustomCamera {
                                id: throughBlocksCamera
                                objectName: "throughBlocksCamera"
                                readonly property var dynamicClipPlanes:
                                    window.viewer.cameraClipPlanes(
                                        scenePosition,
                                        viewCamera.clipDistance)

                                z: viewport.carCameraActive
                                   || viewport.freeCamera
                                   ? 0 : viewport.orbitDistance
                                projection: window.framedProjection(
                                    viewCamera.fieldOfView, dynamicClipPlanes.x,
                                    dynamicClipPlanes.y)
                            }
                        }
                    }

                    Repeater3D {
                        id: throughTrajectoryRows
                        objectName: "throughTrajectoryRows"
                        // The live improvement's name/number changes for every best.
                        // Replacing a QVariantList model destroys every 3D delegate.
                        // Keep the slots; their bindings still follow each current row.
                        readonly property var pathRows: window.viewer.trajectoryPaths
                        model: pathRows.length

                        delegate: TrajectoryPathModel {
                            required property int index
                            raceViewer: window.viewer
                            pathRow: throughTrajectoryRows.pathRows[index] ?? ({})
                            layerStyle:
                                window.visualStyle(pathRow.visualId,
                                                   { color: pathRow.color,
                                                     opacity: pathRow.opacity,
                                                     width: 3 })

                            objectName:
                                "throughBlocksPathModel"
                            visible: layerStyle.throughBlocks
                                     && layerStyle.visible
                                     && (pathRow.visible ?? true)
                        }
                    }

                    // Keyed by count, like the raster cars: a pose list
                    // model would rebuild every car on each pose update.
                    Repeater3D {
                        model: window.viewer.runCount

                        delegate: Node {
                            id: throughCar
                            required property int index
                            readonly property var modelData:
                                window.viewer.runPoses[index]
                            readonly property var layerStyle:
                                window.visualStyle("car:" + (modelData?.styleId ?? ""),
                                                   { color: window.runColor(modelData?.colorIndex ?? index),
                                                     opacity: 1 })
                            objectName: "throughRunCarRoot"
                            visible: layerStyle.visible
                                     && layerStyle.throughBlocks
                                     && !!modelData
                                     && !(modelData.selected
                                          && viewport.carCameraActive
                                          && window.viewer.hideSelectedCar)
                                     && !(modelData.selected
                                          && window.moduleCarShown)
                            position: !modelData ? Qt.vector3d(0, 0, 0)
                                : modelData.selected
                                ? window.viewer.carPosition
                                : modelData.position
                            rotation: !modelData ? Qt.quaternion(1, 0, 0, 0)
                                : modelData.selected
                                ? window.viewer.carRotation
                                : modelData.rotation

                            SimplifiedGameCar {
                                id: throughCarModel
                                layerStyle: throughCar.layerStyle
                                carNumber: modelData?.carNumber ?? 0
                                size: modelData?.carSize ?? Qt.vector3d(1, 1, 1)
                                throughBlocks: true
                            }

                            Repeater3D {
                                model: throughCarModel.shapes.length
                                delegate: Node {
                                    required property int index
                                    readonly property var ellipsoid:
                                        throughCarModel.shapes[index]
                                    position: ellipsoid.position
                                    rotation: ellipsoid.rotation
                                    scale: ellipsoid.radii
                                    Model {
                                        geometry: window.viewer.ellipsoidFilledGeometry
                                        visible: window.renderMode !== "wireframe"
                                        materials: DefaultMaterial {
                                            lighting: DefaultMaterial.NoLighting
                                            vertexColorsEnabled: true
                                            diffuseColor: throughCar.layerStyle.color
                                            opacity: throughCar.layerStyle.opacity
                                            cullMode: Material.NoCulling
                                        }
                                    }
                                    Model {
                                        geometry: window.viewer.ellipsoidWireGeometry
                                        visible: window.renderMode === "wireframe"
                                        materials: DefaultMaterial {
                                            lighting: DefaultMaterial.NoLighting
                                            diffuseColor: throughCar.layerStyle.color
                                            opacity: throughCar.layerStyle.opacity
                                            lineWidth: 1.5
                                            cullMode: Material.NoCulling
                                        }
                                    }
                                }
                            }
                        }
                    }

                    ImprovementCars {
                        objectName: "throughImprovementCarsRoot"
                        visible: window.viewer.improvementCarCount > 0
                                 && layerStyle.visible
                                 && layerStyle.throughBlocks
                    }

                    CuboidEditorScene {
                        objectName: "throughCuboidEditorScene"
                        throughPass: true
                        interactive: viewport.targetMouseEditingAllowed
                    }

                    CustomVolumeEditorScene {
                        objectName: "throughCustomVolumeEditorScene"
                        throughPass: true
                        interactive: viewport.targetMouseEditingAllowed
                    }

                    PoseTargetEditorScene {
                        objectName: "throughPoseTargetEditorScene"
                        throughPass: true
                        interactive: viewport.targetMouseEditingAllowed
                    }
                }

                BoxGizmo {
                    id: boxGizmo
                    objectName: "boxGizmo"
                    anchors.fill: parent
                    z: 1.6
                    readonly property var boxes: window.targetController.cuboidTargets
                    readonly property var box: boxes.editedTarget
                    sourceCamera: viewCamera
                    boxCenter: box.center ?? Qt.vector3d(0, 0, 0)
                    boxSize: box.size ?? Qt.vector3d(1, 1, 1)
                    boxRotation: box.rotation ?? Qt.quaternion(1, 0, 0, 0)
                    active: viewport.gizmo === boxGizmo
                            && window.viewer.loaded && viewport.triggersEditing
                            && viewport.targetMouseEditingAllowed
                            && boxes.editedIndex >= 0 && box.center !== undefined
                            && window.visualStyle("target:cuboid:" + box.id,
                                                  { color: "#55a7d8", opacity: 0.3,
                                                    throughBlocks: false }).visible
                    onMoved: center => boxes.moveSelectedTo(center.x, center.y, center.z)
                    onTurned: rotation => boxes.rotateSelectedTo(rotation)
                    onResized: size => {
                        for (const axis of ["x", "y", "z"]) {
                            if (size[axis] !== boxSize[axis])
                                boxes.resizeSelected(axis, size[axis] - boxSize[axis])
                        }
                    }
                }

                BoxGizmo {
                    id: poseGizmo
                    objectName: "poseGizmo"
                    anchors.fill: parent
                    z: 1.6
                    readonly property var poses: window.targetController.poseTargets
                    readonly property var pose: poses.editedTarget
                    resizable: false
                    sourceCamera: viewCamera
                    boxCenter: pose.position ?? Qt.vector3d(0, 0, 0)
                    boxRotation: pose.rotation ?? Qt.quaternion(1, 0, 0, 0)
                    active: viewport.gizmo === poseGizmo
                            && window.viewer.loaded && viewport.triggersEditing
                            && viewport.targetMouseEditingAllowed
                            && poses.editedIndex >= 0 && pose.position !== undefined
                            && window.visualStyle("target:pose:" + pose.id,
                                                  { color: "#65a7d8", opacity: 0.36,
                                                    throughBlocks: false }).visible
                    // (by how far: a locked wheel's point goes along)
                    onMoved: center => poses.translateSelected(center.x - boxCenter.x,
                                                               center.y - boxCenter.y,
                                                               center.z - boxCenter.z)
                    onTurned: rotation => poses.turnSelectedTo(rotation)
                }

                WhiteboardPlanes {
                    id: whiteboardPlaneView
                    anchors.fill: parent
                    z: 1.75
                    model: window.viewer.whiteboard
                    cameraTarget: viewport.cameraTarget
                    cameraPosition: viewCamera.scenePosition
                    freeCamera: viewport.freeCamera
                    orbitYaw: viewport.orbitYaw
                    orbitPitch: viewport.orbitPitch
                    orbitDistance: viewport.orbitDistance
                    fieldOfView: viewCamera.fieldOfView
                    exactBoardIndex:
                        viewport.exactWhiteboardBoardIndex
                    contentTop: whiteboardOverlay.boardTop
                }

                // The ghost cars (other tabs on this map, TAS together),
                // each named over its car.
                Item {
                    id: ghostLabels
                    objectName: "ghostLabels"
                    anchors.fill: parent
                    z: 1.8
                    visible: window.viewer.loaded
                    readonly property var ghosts: window.viewer.runPoses.filter(
                        pose => pose && String(pose.id).startsWith("ghost:") && !pose.hidden)
                    // the camera moves without telling: placed again 30 times a second
                    property int tick: 0
                    Timer {
                        interval: 33
                        repeat: true
                        running: ghostLabels.visible && ghostLabels.ghosts.length > 0
                        onTriggered: ghostLabels.tick++
                    }
                    Repeater {
                        model: ghostLabels.ghosts.length
                        delegate: Rectangle {
                            id: ghostLabel
                            required property int index
                            readonly property var pose: ghostLabels.ghosts[index]
                            // over the car, where the camera sees it
                            readonly property vector3d at: {
                                ghostLabels.tick
                                ghostLabels.width
                                ghostLabels.height
                                return pose ? rasterMapView.mapFrom3DScene(pose.position.plus(Qt.vector3d(0, 1.4, 0)))
                                            : Qt.vector3d(0, 0, -1)
                            }
                            objectName: "ghostLabel"
                            visible: !!pose && isFinite(at.x) && isFinite(at.y) && at.z > 0
                                     && at.x > -width && at.x < ghostLabels.width + width
                                     && at.y > 0 && at.y < ghostLabels.height + height
                            x: Math.round(at.x - width / 2)
                            y: Math.round(at.y - height)
                            width: ghostName.implicitWidth + 14
                            height: ghostName.implicitHeight + 6
                            radius: height / 2
                            color: Qt.rgba(0.05, 0.07, 0.06, 0.72)
                            border.width: 1
                            border.color: pose ? window.runColor(pose.colorIndex) : "transparent"
                            Label {
                                id: ghostName
                                objectName: "ghostLabelText"
                                anchors.centerIn: parent
                                text: ghostLabel.pose ? String(ghostLabel.pose.name).replace(/^Tab: /, "") : ""
                                color: AppTheme.text
                                font.pixelSize: 11
                            }
                        }
                    }
                }

                Connections {
                    target: window.viewer.whiteboard

                    function onBoardsChanged() {
                        viewport.synchronizeWhiteboardFocus()
                    }
                }

                Connections {
                    target: window.targetController

                    function onCuboidFocusRequested(center, size) {
                        viewport.focusCuboid(center, size)
                    }
                    function onCustomVolumeFocusRequested(center, size) {
                        viewport.focusCuboid(center, size)
                    }
                    function onPoseTargetFocusRequested(center, size) {
                        viewport.focusCuboid(center, size)
                    }
                }

                MouseArea {
                    id: manualInputFocus
                    objectName: "manualInputFocus"
                    anchors.fill: parent
                    z: 2
                    focus: false
                    activeFocusOnTab: true
                    Accessible.role: Accessible.Canvas
                    Accessible.name: qsTr("Race preview")
                    Accessible.focusable: true
                    acceptedButtons: Qt.LeftButton
                    hoverEnabled: true
                    property real previousX: 0
                    property real previousY: 0

                    Keys.priority: Keys.BeforeItem
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_Escape && viewport.wheelVertexPlacementActive) {
                            viewport.wheelVertexPlacement = null
                            event.accepted = true
                            return
                        }
                        viewport.handleCameraPresetKey(event, true)
                        if (!event.accepted)
                            viewport.handleFreeCameraKey(event, true)
                        if (event.accepted)
                            window.stopFollowing()
                        if (!event.accepted)
                            raceControls.handle(event, true)
                    }
                    Keys.onReleased: event => {
                        viewport.handleCameraPresetKey(event, false)
                        if (!event.accepted)
                            viewport.handleFreeCameraKey(event, false)
                        if (!event.accepted)
                            raceControls.handle(event, false)
                    }
                    onActiveFocusChanged: {
                        if (!activeFocus
                            && window.viewer.manualDriving) {
                            window.viewer.releaseManualInputs()
                        }
                        if (!activeFocus) {
                            raceControls.releaseKeys()
                            viewport.releaseFreeMovement()
                        }
                    }

                    onPressed: mouse => {
                        window.stopFollowing()
                        editHistory.beginGesture()
                        manualInputFocus.forceActiveFocus()
                        previousX = mouse.x
                        previousY = mouse.y
                        if (viewport.wheelVertexPlacementActive) {
                            viewport.pickWheelVertex(mouse.x, mouse.y)
                            viewport.cuboidPointerCaptured = true
                            return
                        }
                        viewport.beginViewRotation()
                        if (window.targetController.customVolumeDrawing
                            && viewport.targetMouseEditingAllowed) {
                            const point = viewport.customPlanePoint(
                                mouse.x, mouse.y)
                            window.targetController.customVolumeTargets
                                  .addVertexWorld(
                                      point.x, point.y, point.z)
                            viewport.cuboidPointerCaptured = true
                            return
                        }
                        if (viewport.whiteboardPlaneFocusEnabled()) {
                            const boardIndex =
                                whiteboardPlaneView.pickBoard(
                                    mouse.x, mouse.y)
                            if (boardIndex >= 0
                                && window.viewer.whiteboard
                                         .selectBoard(boardIndex)) {
                                viewport.restoreWhiteboardView(
                                    window.viewer.whiteboard
                                          .boards[boardIndex])
                                viewport.cuboidPointerCaptured = true
                                return
                            }
                        }
                        const view = Preferences.drawTargetsThroughBlocks
                                     ? throughBlocksOverlay
                                     : rasterMapView
                        if (viewport.pointPlacementActive
                            && viewport.targetMouseEditingAllowed) {
                            const picked = window.framedPick(
                                rasterMapView, mouse.x, mouse.y)
                            const point = picked.objectHit
                                          ? picked.scenePosition
                                          : viewport.customPlanePoint(
                                                mouse.x, mouse.y)
                            window.targetController.setEvaluationTargetSetting(
                                "x", String(point.x))
                            window.targetController.setEvaluationTargetSetting(
                                "y", String(point.y))
                            window.targetController.setEvaluationTargetSetting(
                                "z", String(point.z))
                            viewport.pointPlacementActive = false
                            viewport.cuboidPointerCaptured = true
                            return
                        }
                        // the box's or pose's handles are in front of everything
                        if (viewport.gizmo.beginDrag(mouse.x, mouse.y)) {
                            viewport.cuboidPointerCaptured = true
                            return
                        }
                        const hit = viewport.editorPick(view, mouse.x, mouse.y)
                        if (hit && hit.targetIndex !== undefined
                            && viewport.targetMouseEditingAllowed) {
                            viewport.cuboidPointerCaptured = true
                            if (hit.editorKind
                                && hit.editorKind.indexOf("pose-")
                                   === 0) {
                                window.targetController.editTrigger(
                                    "pose", hit.targetIndex)
                            } else if (hit.editorKind
                                && hit.editorKind.indexOf("custom-")
                                   === 0) {
                                window.targetController.editTrigger(
                                    "shape", hit.targetIndex)
                                if (hit.editorKind === "custom-plane") {
                                    window.targetController.customVolumeTargets
                                          .setPlane(
                                              hit.targetIndex,
                                              hit.planeChoice)
                                }
                                viewport.beginCustomInteraction(
                                    hit.editorKind,
                                    hit.vertexIndex,
                                    mouse.x,
                                    mouse.y)
                            } else {
                                window.targetController.editTrigger(
                                    "box", hit.targetIndex)
                            }
                            return
                        }
                    }
                    // A drag moves gizmos and the camera once per frame, to
                    // where the pointer is then: a fast mouse sends many
                    // moves a frame, each worth a whole update.
                    property var pendingMove: null
                    FrameAnimation {
                        running: manualInputFocus.pendingMove !== null
                        onTriggered: manualInputFocus.applyPendingMove()
                    }
                    function applyPendingMove() {
                        const move = pendingMove
                        pendingMove = null
                        if (move)
                            moveTo(move.x, move.y, move.snap)
                    }
                    function moveTo(x, y, snap) {
                        if (viewport.cuboidDragActive) {
                            viewport.gizmo.dragTo(x, y, snap)
                            previousX = x
                            previousY = y
                            return
                        }
                        if (viewport.customVertexDragActive
                            || viewport.customDepthDragActive) {
                            viewport.updateCustomInteraction(x, y)
                            previousX = x
                            previousY = y
                            return
                        }
                        if (viewport.cuboidPointerCaptured)
                            return
                        viewport.leaveExactWhiteboardView()
                        viewport.updateViewRotation(x - previousX, y - previousY)
                        previousX = x
                        previousY = y
                    }
                    onPositionChanged: mouse => {
                        if (mouse.buttons & Qt.LeftButton)
                            // (Ctrl: a box or pose turns in steps)
                            pendingMove = { x: mouse.x, y: mouse.y,
                                            snap: (mouse.modifiers & Qt.ControlModifier) !== 0 }
                        else
                            viewport.gizmo.hover(mouse.x, mouse.y)
                    }
                    onExited: viewport.gizmo.hovered = ""
                    cursorShape: viewport.wheelVertexPlacementActive ? Qt.CrossCursor
                                 : viewport.gizmo.lit !== "" ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onReleased: {
                        applyPendingMove()
                        viewport.gizmo.endDrag()
                        viewport.endCustomInteraction()
                        viewport.cuboidPointerCaptured = false
                        if (window.viewer.manualDriving
                            || window.viewer.takeOverOnInput
                            || viewport.freeCamera)
                            manualInputFocus.forceActiveFocus()
                        editHistory.endGesture()
                    }
                    onCanceled: {
                        pendingMove = null
                        viewport.gizmo.endDrag()
                        viewport.endCustomInteraction()
                        viewport.cuboidPointerCaptured = false
                        editHistory.endGesture()
                    }
                    onWheel: wheel => {
                        if (viewport.zoomOrbit(wheel.angleDelta.y)) {
                            wheel.accepted = true
                            window.stopFollowing()
                        }
                    }
                }

                WhiteboardOverlay {
                    id: whiteboardOverlay
                    objectName: "whiteboardOverlay"
                    onEditGestureStarted: {
                        window.stopFollowing()
                        editHistory.beginGesture()
                    }
                    onEditGestureFinished: editHistory.endGesture()
                    anchors.fill: parent
                    z: 2.5
                    model: window.viewer.whiteboard
                    available: window.viewer.loaded
                    captureViewpoint: function() {
                        return viewport.captureWhiteboardView()
                    }
                    restoreViewpoint: function(board) {
                        viewport.restoreWhiteboardView(board)
                    }
                    afterPickUp: function() {
                        viewport.enableFreeCamera()
                    }
                    imageExportInProgress:
                        viewport.exportingWhiteboardImage
                    exportBackgroundImage: function(index, fileUrl) {
                        return viewport.exportWhiteboardBackground(
                                    index, fileUrl)
                    }
                    toolbarMaximumWidth: whiteboardToolbarHost.width
                    toolbarHost: whiteboardToolbarHost
                    drawingListHost: whiteboardDrawingListHost
                    visible: !viewport.exportingWhiteboardImage
                }

                EvaluationOverlay {
                    id: evaluationOverlay
                    anchors.fill: parent
                    controller: window.targetController
                    viewer: window.viewer
                    projector: rasterMapView
                    pickAt: (x, y) => window.framedPick(rasterMapView, x, y)
                    suppressed: viewport.exportingWhiteboardImage
                }

                Column {
                    id: raceViewHint
                    objectName: "raceViewHint"
                    // in the part of the race view no panel covers (DockLayoutModel::freeCenter)
                    readonly property rect area: {
                        const free = dockSpace.layout.freeCenter
                        if (free.width <= 0 || free.height <= 0)
                            return Qt.rect(0, 0, parent.width, parent.height)
                        const from = dockSpace.mapToItem(parent, free.x, free.y)
                        const to = dockSpace.mapToItem(parent, free.x + free.width, free.y + free.height)
                        return Qt.rect(from.x, from.y, to.x - from.x, to.y - from.y)
                    }
                    x: area.x + (area.width - width) / 2
                    y: area.y + (area.height - height) / 2
                    width: Math.max(120, Math.min(area.width / AppTheme.zoom - 60, 430))
                    scale: AppTheme.zoom
                    spacing: 12
                    visible: !window.viewer.loaded
                             && !viewport.exportingWhiteboardImage

                    BusyIndicator {
                        anchors.horizontalCenter: parent.horizontalCenter
                        running: window.viewer.loading
                        visible: running
                    }

                    Label {
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        text: window.viewer.loading
                              ? window.viewer.statusText
                              : qsTr("Open a replay or challenge with File > Open map or replay.")
                        color: AppTheme.viewerOverlayText
                        wrapMode: Text.WordWrap
                        font.pixelSize: 16
                    }

                    Label {
                        width: parent.width
                        visible: !window.viewer.loading
                                 && window.viewer.statusText
                                    !== qsTr("No map loaded")
                                 && !mapFailure.visible
                        horizontalAlignment: Text.AlignHCenter
                        text: window.viewer.statusText
                        color: "#f0a19e"
                        wrapMode: Text.WordWrap
                        font.pixelSize: 12
                    }

                    FailureNotice {
                        id: mapFailure
                        objectName: "viewerFailure"
                        width: parent.width
                        visible: !window.viewer.loading
                                 && reason.length > 0
                        failure: window.viewer.statusFailure
                        textColor: AppTheme.viewerOverlayText
                        detailsColor: AppTheme.viewerOverlayMuted
                    }

                }
            }
        }

        Component.onCompleted: {
            AppTheme.backdrop = raceBackdrop
            AppTheme.blurred = blurredRace
            AppTheme.panelMap = Qt.binding(function() {
                return Qt.vector4d(ui.x - raceBackdrop.x, ui.y - raceBackdrop.y,
                                   window.width, window.height)
            })
        }
    }

    // ---- panels and menus (scaled by View > Zoom) ------------------------------
    Item {
        id: ui
        objectName: "uiLayer"
        width: window.uiWidth
        height: window.uiHeight
        scale: AppTheme.zoom
        transformOrigin: Item.TopLeft

        DockSpace {
            id: dockSpace
            objectName: "dockSpace"
            y: window.menuBarHeight + window.tabBarHeight
            width: parent.width
            height: parent.height - y
            backdropOrigin: Qt.point(dockSpace.x * AppTheme.zoom - raceBackdrop.x,
                                     dockSpace.y * AppTheme.zoom - raceBackdrop.y)
            maximizedPanel: window.codeEditorExpanded ? "code" : ""
            onMaximizeEnded: window.codeEditorExpanded = false
            savedState: String(Preferences.uiSetting("layout", ""))
            onStateSaved: state => Preferences.setUiSetting("layout", state)
            defaultLayout: window.defaultLayout

            Binding {
                target: window.localControl
                property: "voiceDockLayout"
                value: dockSpace.layout
                when: !!window.localControl
                restoreMode: Binding.RestoreNone
            }
            Binding {
                target: window.localControl
                property: "voiceDockReady"
                value: dockSpace.ready && !dockSpace.dragFrame && !dockSpace.splitting && !dockSpace.maximizedPanel
                when: !!window.localControl
                restoreMode: Binding.RestoreNone
            }

            // following someone in TAS together: said over the race view, with a way to stop
            Rectangle {
                id: followingChip
                objectName: "followingChip"
                visible: window.together !== null && window.together.following.length > 0
                z: 1000
                // (top left of the race view, under the whiteboard's toolbar: clear of the car and of the panels
                // that float by the race view's right edge)
                x: dockSpace.layout.center.x + 12
                y: dockSpace.layout.center.y + AppTheme.headerHeight + 64
                width: followingRow.implicitWidth + 20
                height: followingRow.implicitHeight + 12
                radius: height / 2
                color: AppTheme.overlayStrong
                border.width: 1
                border.color: AppTheme.accentBorder
                RowLayout {
                    id: followingRow
                    anchors.centerIn: parent
                    spacing: 10
                    Rectangle {
                        implicitWidth: 8
                        implicitHeight: 8
                        radius: 4
                        color: AppTheme.accent
                    }
                    Label {
                        objectName: "followingText"
                        text: window.together ? qsTr("Following %1").arg(window.together.followingName) : ""
                        color: AppTheme.text
                        font.weight: Font.Medium
                    }
                    ThemedButton {
                        text: qsTr("Stop")
                        implicitHeight: 24
                        font.pixelSize: 11
                        onClicked: window.together.following = ""
                    }
                }
            }

            DockPanel {
                id: inputsPanel
                objectName: "inputsPanel"
                panelId: "inputs"
                title: qsTr("Inputs")

                Rectangle {
                    id: timelinePanel
                    objectName: "timelinePanel"
                    anchors.fill: parent
                    color: AppTheme.panel
                    // wide enough (time across, mostly): the time, the tick and
                    // the legend on one line above the timeline
                    readonly property bool oneRow: width >= 520

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 0

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: timelinePanel.oneRow ? 32 : 62
                            color: AppTheme.panelAlternate

                            GridLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 14
                                anchors.rightMargin: timelinePanel.oneRow ? 44 : 14
                                anchors.topMargin: timelinePanel.oneRow ? 0 : 8
                                anchors.bottomMargin: timelinePanel.oneRow ? 0 : 8
                                flow: timelinePanel.oneRow ? GridLayout.LeftToRight : GridLayout.TopToBottom
                                columnSpacing: 14
                                rowSpacing: 2

                                Label {
                                    objectName: "timelineTimeLabel"
                                    Layout.alignment: Qt.AlignVCenter
                                    text: timelinePanel.oneRow ? window.viewer.timeText
                                                               : window.viewer.timeText.replace(" / ", "\n/ ")
                                    color: AppTheme.text
                                    font.family: "monospace"
                                    font.pixelSize: 12
                                    font.weight: Font.Medium
                                }

                                Label {
                                    Layout.alignment: Qt.AlignVCenter
                                    text: window.viewer.runCount > 0
                                          ? qsTr("Tick %1 / %2 · 100 Hz")
                                                .arg(window.viewer.currentTick)
                                                .arg(Math.max(0,
                                                              window.viewer.tickCount - 1))
                                          : window.viewer.loaded
                                            ? qsTr("Map loaded · no search run")
                                            : qsTr("100 physics ticks / second")
                                    color: AppTheme.textMuted
                                    font.pixelSize: 10
                                }

                                RowLayout {
                                    visible: timelinePanel.oneRow
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 8
                                    Item { Layout.fillWidth: true }
                                    Repeater {
                                        model: [{ label: qsTr("Steer"), color: AppTheme.info },
                                                { label: qsTr("Accelerate"), color: AppTheme.accent },
                                                { label: qsTr("Brake"), color: AppTheme.error }]
                                        delegate: RowLayout {
                                            required property var modelData
                                            spacing: 5
                                            Rectangle {
                                                Layout.preferredWidth: 10
                                                Layout.preferredHeight: 10
                                                radius: 2
                                                color: modelData.color
                                            }
                                            Label {
                                                text: modelData.label
                                                color: AppTheme.viewerOverlayMuted
                                                font.pixelSize: 10
                                            }
                                        }
                                    }
                                }
                            }
                            ThemedIconButton {
                                objectName: "timelineRotateButton"
                                anchors.right: parent.right
                                anchors.rightMargin: timelinePanel.oneRow ? 8 : 12
                                implicitWidth: timelinePanel.oneRow ? 26 : 30
                                implicitHeight: timelinePanel.oneRow ? 26 : 30
                                anchors.verticalCenter: parent.verticalCenter
                                icon.source: "qrc:/icons/rotate-cw.svg"
                                checkable: true
                                checked: timelinePreferences.horizontal
                                ToolTip.visible: hovered
                                ToolTip.text: checked ? qsTr("Time down") : qsTr("Time across")
                                onClicked: timelinePreferences.horizontal = checked
                            }
                        }

                        // the timeline, and the whole run after it (right of it,
                        // or under it when time goes across)
                        GridLayout {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            columns: timelinePreferences.horizontal ? 1 : 2
                            rowSpacing: 0
                            columnSpacing: 0

                            RaceTimeline {
                                id: raceTimeline
                                objectName: "raceTimeline"
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                viewer: window.viewer
                                enabled: window.viewer.runCount > 0
                                         && !window.viewer.manualDriving
                                pixelsPerTick: 3
                                horizontal: timelinePreferences.horizontal

                                QtObject {
                                    id: timelinePreferences
                                    property bool horizontal: String(AppSettings.value(
                                        "timeline/horizontal", false)) === "true"
                                    onHorizontalChanged: AppSettings.setValue(
                                        "timeline/horizontal", horizontal)
                                }
                            }

                            RaceOverview {
                                id: raceOverview
                                objectName: "raceOverview"
                                Layout.fillWidth: horizontal
                                Layout.fillHeight: !horizontal
                                Layout.preferredWidth: horizontal ? -1 : 30
                                Layout.preferredHeight: horizontal ? 26 : -1
                                viewer: window.viewer
                                enabled: raceTimeline.enabled
                                horizontal: timelinePreferences.horizontal
                                windowTicks: raceTimeline.visibleTicks

                                // the time a click goes to
                                Rectangle {
                                    objectName: "raceOverviewReadout"
                                    visible: raceOverview.readoutShown
                                    x: raceOverview.horizontal ? raceOverview.readoutAlong - width / 2 : -width - 6
                                    y: raceOverview.horizontal ? -height - 4 : raceOverview.readoutAlong - height / 2
                                    width: readoutLabel.implicitWidth + 12
                                    height: readoutLabel.implicitHeight + 6
                                    radius: 4
                                    color: Qt.rgba(0, 0, 0, 0.75)

                                    Label {
                                        id: readoutLabel
                                        anchors.centerIn: parent
                                        text: raceOverview.readoutText
                                        color: AppTheme.viewerOverlayText
                                        font.pixelSize: 11
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 50
                            visible: !timelinePanel.oneRow
                            color: AppTheme.panelAlternate

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                spacing: 10

                                Rectangle {
                                    Layout.preferredWidth: 10
                                    Layout.preferredHeight: 10
                                    radius: 2
                                    color: AppTheme.info
                                }
                                Label {
                                    text: qsTr("Steer")
                                    color: AppTheme.viewerOverlayMuted
                                    font.pixelSize: 10
                                }
                                Rectangle {
                                    Layout.preferredWidth: 10
                                    Layout.preferredHeight: 10
                                    radius: 2
                                    color: AppTheme.accent
                                }
                                Label {
                                    text: qsTr("Accelerate")
                                    color: AppTheme.viewerOverlayMuted
                                    font.pixelSize: 10
                                }
                                Rectangle {
                                    Layout.preferredWidth: 10
                                    Layout.preferredHeight: 10
                                    radius: 2
                                    color: AppTheme.error
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Brake")
                                    color: AppTheme.viewerOverlayMuted
                                    font.pixelSize: 10
                                }
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: graphicsPanel
                objectName: "graphicsPanel"
                panelId: "graphics"
                title: qsTr("Graphics")
                minimumContentWidth: 260

                GraphicsInspector {
                    id: graphicsInspector
                    anchors.fill: parent
                    viewer: window.viewer
                    controller: window.controller
                    editHistory: editHistory
                    renderMode: window.renderMode
                    simplifiedAvailable: flatMap.available
                    moduleRenderLabel: moduleRenderView.available
                                       ? moduleRenderView.label : ""
                    moduleRenderStatus: window.renderMode === "simplified" ? flatMap.error : moduleRenderView.status
                    moduleRenderProblem: moduleRenderView.problem
                    moduleRenderLoading: moduleRenderView.loading
                    moduleRenderLoadingSeconds: moduleRenderView.loadingSeconds
                    simplifiedGameCar: window.simplifiedGameCar
                    simplifiedGameCarAvailable: window.simplifiedGameCarAvailable
                    onSimplifiedGameCarRequested: show => Preferences.setUiSetting("simplifiedGameCar", show)
                    moduleGameCar: window.moduleGameCar
                    texturedWireframe: window.texturedWireframe
                    onTexturedWireframeRequested: show => Preferences.setUiSetting("texturedWireframe", show)
                    onModuleGameCarRequested: show => {
                        window.moduleGameCar = show
                        Preferences.setUiSetting("moduleGameCar", show)
                    }
                    onRenderModeRequested: mode => {
                        window.renderMode = mode
                        Preferences.setUiSetting("renderMode", mode)
                    }
                }
            }

            DockPanel {
                id: racePanel
                objectName: "racePanel"
                panelId: "race"
                title: qsTr("Race view")
                available: Preferences.viewerVisible

                Rectangle {
                    id: raceViewerHeader
                    objectName: "raceViewerHeader"
                    anchors.fill: parent
                    color: "transparent"

                    RowLayout {
                        id: headerControlsRow
                        objectName: "headerControlsRow"
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        spacing: 10

                        ColumnLayout {
                            id: raceViewerTitleBlock
                            objectName: "raceViewerTitleBlock"
                            visible: raceViewerHeader.width >= 470
                            Layout.fillWidth: true
                            Layout.minimumWidth:
                                visible ? (raceViewerHeader.width < 650
                                           ? 100 : 150) : 0
                            Layout.alignment: Qt.AlignVCenter
                            spacing: 0

                            // (the panel's title says Race view already)
                            Label {
                                Layout.fillWidth: true
                                text: window.viewer.loaded
                                      ? qsTr("%1 FPS").arg(Math.round(window.measuredFps))
                                      : window.viewer.statusText
                                color: AppTheme.viewerOverlayMuted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }

                            Label {
                                objectName: "replayVerdictLabel"
                                Layout.fillWidth: true
                                visible: text.length > 0
                                text: window.viewer.replayVerdictLabel
                                color: AppTheme.viewerOverlayMuted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                HoverHandler { id: replayVerdictHover }
                                ToolTip.visible: replayVerdictHover.hovered && ToolTip.text.length > 0
                                ToolTip.text: window.viewer.replayVerdictText
                            }

                            Label {
                                id: tmUnlimiterLabel
                                objectName: "tmUnlimiterLabel"
                                Layout.fillWidth: true
                                visible: window.viewer.loaded && window.viewer.mapBuiltAsWithTMUnlimiter
                                text: qsTr("Map built as with TMUnlimiter")
                                color: AppTheme.viewerOverlayMuted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                HoverHandler { id: tmUnlimiterHover }
                                ToolTip.visible: tmUnlimiterHover.hovered
                                ToolTip.text: qsTr("The TMUnlimiter mod changes the ground under some blocks, and this map is built as the mod builds it. The game without the mod builds it differently.")
                            }
                        }

                        StyledComboBox {
                            id: runSelector

                            objectName: "runSelector"
                            Layout.preferredWidth:
                                raceViewerHeader.width < 650 ? 118 : 160
                            Layout.alignment: Qt.AlignVCenter
                            model: window.viewer.runOptions
                            textRole: "name"
                            valueRole: "id"
                            // (while driving too: another run chosen ends the drive, kept as an attempt)
                            enabled: count > 0

                            function synchronizeSelection() {
                                const selected = indexOfValue(
                                    window.viewer.selectedRunId)
                                if (selected >= 0
                                    && currentIndex !== selected) {
                                    currentIndex = selected
                                }
                            }

                            Component.onCompleted:
                                synchronizeSelection()
                            onModelChanged:
                                Qt.callLater(synchronizeSelection)
                            onActivated: selectedIndex =>
                                window.viewer.selectedRunId =
                                    valueAt(selectedIndex)

                            Connections {
                                target: window.viewer

                                function onRunsChanged() {
                                    Qt.callLater(
                                        runSelector.synchronizeSelection)
                                }
                                function onSelectedRunChanged() {
                                    runSelector.synchronizeSelection()
                                }
                            }
                        }


                        ThemedButton {
                            objectName: "resetViewButton"
                            Layout.alignment: Qt.AlignVCenter
                            Layout.preferredWidth:
                                raceViewerHeader.width < 650 ? 86 : 100
                            text: qsTr("Reset view")
                            enabled: window.viewer.loaded
                            onClicked: {
                                viewport.orbitYaw = 35
                                viewport.orbitPitch = -20
                                viewport.orbitDistance = 38
                                viewport.focusCurrentCar()
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: cameraPanel
                objectName: "cameraPanel"
                panelId: "camera"
                title: qsTr("Camera")
                available: Preferences.viewerVisible && window.viewer.loaded

                Rectangle {
                    id: cameraFocusToolbar
                    objectName: "cameraFocusToolbar"
                    anchors.fill: parent
                    color: "transparent"

                    GridLayout {
                        id: cameraFocusControls
                        anchors.centerIn: parent
                        columns: cameraFocusToolbar.width < 440 ? 3 : 6
                        columnSpacing: 4
                        rowSpacing: 4

                        ThemedButton {
                            objectName: "freeCameraButton"
                            Layout.preferredWidth: Math.max(58, implicitWidth)
                            Layout.preferredHeight: 32
                            text: qsTr("Free")
                            highlighted: viewport.freeCamera
                            Accessible.name: qsTr("Free camera")
                            onClicked: {
                                viewport.enableFreeCamera()
                                manualInputFocus.forceActiveFocus()
                            }
                        }

                        ThemedButton {
                            objectName: "orbitalCameraButton"
                            Layout.preferredWidth: Math.max(70, implicitWidth)
                            Layout.preferredHeight: 32
                            text: qsTr("Orbital")
                            enabled: window.viewer.runCount > 0
                            highlighted: enabled
                                         && viewport.orbitalCamera
                            Accessible.name: qsTr("Orbital camera")
                            onClicked: {
                                viewport.enableOrbitalCamera()
                                manualInputFocus.forceActiveFocus()
                            }
                        }

                        ThemedButton {
                            id: farCameraControl
                            objectName: "focusCarButton"
                            Layout.preferredWidth: Math.max(52, implicitWidth)
                            Layout.preferredHeight: 32
                            text: qsTr("Far")
                            enabled: window.viewer.runCount > 0
                                     && window.viewer.carCameras.includes(1)
                            highlighted: enabled
                                && viewport.carCameraActive
                                && window.viewer.cameraPreset === 1
                            Accessible.name: qsTr("Far car camera")
                            onClicked: {
                                window.stopFollowing()
                                window.viewer.cameraPreset = 1
                                viewport.focusCurrentCar()
                                manualInputFocus.forceActiveFocus()
                            }
                        }

                        ThemedButton {
                            id: nearCameraControl
                            objectName: "nearCameraButton"
                            Layout.preferredWidth: Math.max(60, implicitWidth)
                            Layout.preferredHeight: 32
                            text: qsTr("Near")
                            enabled: window.viewer.runCount > 0
                                     && window.viewer.carCameras.includes(2)
                            highlighted: enabled
                                && viewport.carCameraActive
                                && window.viewer.cameraPreset === 2
                            Accessible.name: qsTr("Near car camera")
                            onClicked: {
                                window.stopFollowing()
                                window.viewer.cameraPreset = 2
                                viewport.focusCurrentCar()
                                manualInputFocus.forceActiveFocus()
                            }
                        }

                        ThemedButton {
                            id: internalCameraControl
                            objectName: "internalCameraButton"
                            Layout.preferredWidth: Math.max(82, implicitWidth)
                            Layout.preferredHeight: 32
                            text: qsTr("Internal")
                            enabled: window.viewer.runCount > 0
                                     && window.viewer.carCameras.includes(3)
                            highlighted: enabled
                                && viewport.carCameraActive
                                && window.viewer.cameraPreset === 3
                            Accessible.name: qsTr("Internal car camera")
                            onClicked: {
                                window.stopFollowing()
                                window.viewer.cameraPreset = 3
                                viewport.focusCurrentCar()
                                manualInputFocus.forceActiveFocus()
                            }
                        }

                        ThemedButton {
                            objectName: "focusObjectButton"
                            Layout.preferredWidth: 64
                            Layout.preferredHeight: 32
                            text: qsTr("Target")
                            enabled: viewport.hasObjectFocus
                            highlighted: !viewport.freeCamera
                                         && viewport.cuboidFocused
                            Accessible.name: qsTr("Focus selected target")
                            onClicked: {
                                viewport.focusLastObject()
                                manualInputFocus.forceActiveFocus()
                            }
                        }
                    }
                }
            }

            // the car's speed, and its gear and revs, big (closed at first)
            DockPanel {
                objectName: "speedometerPanel"
                panelId: "speedometer"
                title: qsTr("Speedometer")
                available: Preferences.viewerVisible && window.viewer.loaded

                CarGauges {
                    anchors.centerIn: parent
                    viewer: window.viewer
                    speedShown: true
                }
            }
            DockPanel {
                objectName: "gearRevsPanel"
                panelId: "gearRevs"
                title: qsTr("Gear and revs")
                available: Preferences.viewerVisible && window.viewer.loaded

                CarGauges {
                    anchors.centerIn: parent
                    viewer: window.viewer
                    revsShown: true
                }
            }

            DockPanel {
                id: telemetryPanel
                objectName: "telemetryPanel"
                panelId: "telemetry"
                title: qsTr("Scripted telemetry")
                available: Preferences.viewerVisible && window.viewer.loaded
                // every line of it (a floating group grows to show them)
                minimumContentHeight: scriptedTelemetryText.implicitHeight + 12

                Rectangle {
                    id: scriptedTelemetry
                    objectName: "scriptedTelemetry"
                    anchors.fill: parent
                    color: "transparent"

                    RowLayout {
                        id: scriptedTelemetryContent
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 4

                        // the room the edit button leaves, however long the
                        // text (asking for its own width pushed the button
                        // out of the panel)
                        Label {
                            id: scriptedTelemetryText
                            objectName: "scriptedTelemetryText"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            Layout.alignment: Qt.AlignTop
                            text: viewport.renderTelemetry(
                                      window.viewer.telemetryScript)
                            textFormat: Text.RichText
                            color: AppTheme.viewerOverlayText
                            font.pixelSize: 12
                            font.family: "monospace"
                            wrapMode: Text.Wrap
                            Accessible.name: qsTr("Scripted telemetry")
                            Accessible.description: text
                        }

                        // an icon button (a ThemedButton draws text only, and
                        // the pencil character it had shows in few fonts)
                        ThemedIconButton {
                            id: editTelemetryButton
                            objectName: "editTelemetryButton"
                            Layout.preferredWidth: 26
                            Layout.preferredHeight: 26
                            Layout.alignment: Qt.AlignTop
                            icon.source: "qrc:/icons/pencil.svg"
                            icon.width: 14
                            icon.height: 14
                            Accessible.name: qsTr("Edit scripted telemetry")
                            onClicked: telemetryEditorDialog.open()
                            ToolTip.visible: hovered
                            ToolTip.delay: 350
                            ToolTip.text: qsTr("Edit scripted telemetry")
                        }
                    }
                }
            }

            DockPanel {
                id: splitsPanel
                objectName: "splitsPanel"
                panelId: "splits"
                title: qsTr("Splits")
                // Always there with the race view: hiding it until the first
                // checkpoint moved every other panel each time a run played
                // or jumped past it.
                available: Preferences.viewerVisible

                Rectangle {
                    id: checkpointSplitOverlay
                    objectName: "checkpointSplitOverlay"
                    anchors.fill: parent
                    color: "transparent"
                    clip: true

                    Binding {
                        target: window.viewer
                        property: "previewSplitsEnabled"
                        value: checkpointSplitOverlay.visible
                    }

                    Rectangle {
                        id: checkpointSplitHeader
                        objectName: "checkpointSplitHeader"
                        anchors.top: parent.top
                        anchors.left: parent.left
                        anchors.right: parent.right
                        height: 38
                        color: AppTheme.viewerOverlayControl

                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Splits")
                            color: AppTheme.viewerOverlayText
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }

                        Label {
                            visible: window.viewer.previewHasComparison
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            text: "Δ"
                            color: AppTheme.viewerOverlayMuted
                            font.pixelSize: 11
                            Accessible.name: qsTr("Time difference against the comparison run")
                        }
                    }

                    ListView {
                        id: checkpointSplitList
                        objectName: "checkpointSplitList"
                        anchors.top: checkpointSplitHeader.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        model: checkpointSplitOverlay.visible ? window.viewer.previewSplitRows : []
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true

                        onCountChanged: {
                            if (count > 0)
                                positionViewAtEnd()
                        }

                        ScrollBar.vertical: ScrollBar {
                            policy: checkpointSplitList.contentHeight
                                    > checkpointSplitList.height
                                    ? ScrollBar.AsNeeded
                                    : ScrollBar.AlwaysOff
                        }

                        Label {
                            objectName: "checkpointSplitEmpty"
                            anchors.fill: parent
                            anchors.margins: 12
                            visible: checkpointSplitList.count === 0
                            text: qsTr("Checkpoint, finish and trigger times show here as the run passes them.")
                            color: AppTheme.viewerOverlayMuted
                            wrapMode: Text.WordWrap
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            font.pixelSize: 11
                        }

                        delegate: Rectangle {
                            required property int index
                            required property var modelData
                            objectName: "checkpointSplitRow_" + index
                            width: checkpointSplitList.width
                            height: 36
                            color: modelData.isFinish
                                   ? "#244b34"
                                   : "transparent"

                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                height: 1
                                color: AppTheme.viewerOverlayBorder
                                opacity: 0.5
                            }

                            RowLayout {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 8

                                ControlsImpl.IconImage {
                                    objectName: "triggerSplitIcon_" + index
                                    visible: !!modelData.trigger
                                    source: modelData.shape ? "qrc:/icons/pentagon.svg" : "qrc:/icons/box.svg"
                                    Layout.preferredWidth: 13
                                    Layout.preferredHeight: 13
                                    color: AppTheme.viewerOverlayMuted
                                }

                                Label {
                                    objectName:
                                        "checkpointSplitLabel_" + index
                                    Layout.fillWidth: true
                                    text: modelData.label
                                    Accessible.name: modelData.trigger ? qsTr("Trigger %1").arg(text) : text
                                    color: modelData.isFinish
                                           ? "#8ee1ac"
                                           : AppTheme.viewerOverlayText
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    font.weight: modelData.isFinish
                                                 ? Font.DemiBold
                                                 : Font.Normal
                                }

                                Label {
                                    objectName:
                                        "checkpointSplitTime_" + index
                                    Layout.alignment: Qt.AlignRight
                                    text: modelData.time
                                    color: modelData.isFinish
                                           ? "#8ee1ac"
                                           : AppTheme.viewerOverlayMuted
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                }

                                Label {
                                    objectName: "checkpointSplitDelta_" + index
                                    visible: window.viewer.previewHasComparison
                                    Layout.preferredWidth: 64
                                    horizontalAlignment: Text.AlignRight
                                    text: modelData.delta ?? "—"
                                    color: AppTheme.viewerOverlayMuted
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                    Accessible.name: modelData.delta !== undefined
                                                     ? qsTr("Comparison difference %1").arg(text)
                                                     : qsTr("No matching comparison split")
                                }
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: playbackPanel
                objectName: "playbackPanel"
                panelId: "playback"
                title: qsTr("Playback")
                available: Preferences.viewerVisible

                Rectangle {
                    id: playbackDock
                    objectName: "playbackDock"
                    readonly property bool compact: width < 400
                    // room for the Go to field beside the buttons
                    readonly property bool roomForGoTo: width >= 440
                    anchors.fill: parent
                    color: "transparent"

                    GridLayout {
                        anchors.centerIn: parent
                        width: playbackDock.roomForGoTo ? parent.width - 20 : implicitWidth
                        columns: playbackDock.compact ? 4 : playbackDock.roomForGoTo ? 6 : 5
                        columnSpacing: 8
                        rowSpacing: 4

                        ThemedToolButton {
                            id: jumpStartButton
                            objectName: "jumpStartButton"
                            Layout.preferredWidth: 42
                            Layout.preferredHeight: 42
                            implicitWidth: 42
                            implicitHeight: 42
                            text: ""
                            enabled: window.viewer.runCount > 0
                            palette.buttonText: AppTheme.viewerOverlayText
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Go to start and focus car")
                            onClicked: {
                                window.viewer.jumpToStart()
                                viewport.resetCameraFocus()
                            }

                            contentItem: Item {
                                Item {
                                    objectName: "jumpStartTransportIcon"
                                    anchors.centerIn: parent
                                    width: 18
                                    height: 18

                                    Rectangle {
                                        x: 2
                                        y: 2
                                        width: 3
                                        height: 14
                                        radius: 1
                                        color:
                                            jumpStartButton.effectiveTextColor
                                    }

                                    Canvas {
                                        anchors.fill: parent
                                        property color iconColor:
                                            jumpStartButton.effectiveTextColor
                                        antialiasing: true
                                        onIconColorChanged: requestPaint()
                                        onPaint: {
                                            const context = getContext("2d")
                                            context.clearRect(0, 0,
                                                              width, height)
                                            context.fillStyle = iconColor
                                            context.beginPath()
                                            context.moveTo(15, 2)
                                            context.lineTo(6, 9)
                                            context.lineTo(15, 16)
                                            context.closePath()
                                            context.fill()
                                        }
                                    }
                                }
                            }
                        }

                        ThemedToolButton {
                            id: playPauseButton
                            objectName: "playPauseButton"
                            Layout.preferredWidth: 42
                            Layout.preferredHeight: 42
                            implicitWidth: 42
                            implicitHeight: 42
                            text: ""
                            // (while driving: pauses and goes on with the drive)
                            enabled: window.viewer.runCount > 0
                            palette.buttonText:
                                AppTheme.viewerOverlayText
                            ToolTip.visible: hovered
                            ToolTip.text: window.viewer.playing
                                          ? qsTr("Pause")
                                          : qsTr("Play")
                            onClicked: window.viewer.togglePlayback()

                            contentItem: Item {
                                Canvas {
                                    objectName: "playTransportIcon"
                                    anchors.centerIn: parent
                                    width: 18
                                    height: 18
                                    visible: !window.viewer.playing
                                    property color iconColor:
                                        playPauseButton.effectiveTextColor
                                    antialiasing: true
                                    onIconColorChanged: requestPaint()
                                    onPaint: {
                                        const context = getContext("2d")
                                        context.clearRect(0, 0,
                                                          width, height)
                                        context.fillStyle = iconColor
                                        context.beginPath()
                                        context.moveTo(4, 2)
                                        context.lineTo(16, 9)
                                        context.lineTo(4, 16)
                                        context.closePath()
                                        context.fill()
                                    }
                                }

                                Item {
                                    objectName: "pauseTransportIcon"
                                    anchors.centerIn: parent
                                    width: 18
                                    height: 18
                                    visible: window.viewer.playing

                                    Rectangle {
                                        x: 3
                                        y: 2
                                        width: 4
                                        height: 14
                                        radius: 1
                                        color:
                                            playPauseButton.effectiveTextColor
                                    }

                                    Rectangle {
                                        x: 11
                                        y: 2
                                        width: 4
                                        height: 14
                                        radius: 1
                                        color:
                                            playPauseButton.effectiveTextColor
                                    }
                                }
                            }
                        }

                        ThemedToolButton {
                            id: jumpEndButton
                            objectName: "jumpEndButton"
                            Layout.preferredWidth: 42
                            Layout.preferredHeight: 42
                            implicitWidth: 42
                            implicitHeight: 42
                            text: ""
                            enabled: window.viewer.runCount > 0
                                     && !window.viewer.manualDriving
                            palette.buttonText: AppTheme.viewerOverlayText
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Go to end")
                            onClicked: window.viewer.jumpToEnd()

                            contentItem: Item {
                                Item {
                                    objectName: "jumpEndTransportIcon"
                                    anchors.centerIn: parent
                                    width: 18
                                    height: 18

                                    Canvas {
                                        anchors.fill: parent
                                        property color iconColor:
                                            jumpEndButton.effectiveTextColor
                                        antialiasing: true
                                        onIconColorChanged: requestPaint()
                                        onPaint: {
                                            const context = getContext("2d")
                                            context.clearRect(0, 0,
                                                              width, height)
                                            context.fillStyle = iconColor
                                            context.beginPath()
                                            context.moveTo(3, 2)
                                            context.lineTo(12, 9)
                                            context.lineTo(3, 16)
                                            context.closePath()
                                            context.fill()
                                        }
                                    }

                                    Rectangle {
                                        x: 13
                                        y: 2
                                        width: 3
                                        height: 14
                                        radius: 1
                                        color:
                                            jumpEndButton.effectiveTextColor
                                    }
                                }
                            }
                        }

                        // Held: the race runs backwards.
                        ThemedToolButton {
                            id: rewindButton
                            objectName: "rewindButton"
                            Layout.preferredWidth: 42
                            Layout.preferredHeight: 42
                            implicitWidth: 42
                            implicitHeight: 42
                            text: ""
                            enabled: window.viewer.runCount > 0
                            down: window.viewer.rewinding
                            palette.buttonText: AppTheme.viewerOverlayText
                            ToolTip.visible: hovered
                            ToolTip.text: { raceControls.revision; return qsTr("Rewind while held (%1)").arg(raceControls.keyText("rewind")) }
                            onPressed: window.viewer.beginRewind()
                            onReleased: window.viewer.endRewind()
                            onCanceled: window.viewer.endRewind()

                            contentItem: Item {
                                Canvas {
                                    objectName: "rewindTransportIcon"
                                    anchors.centerIn: parent
                                    width: 18
                                    height: 18
                                    property color iconColor:
                                        rewindButton.effectiveTextColor
                                    antialiasing: true
                                    onIconColorChanged: requestPaint()
                                    onPaint: {
                                        const context = getContext("2d")
                                        context.clearRect(0, 0, width, height)
                                        context.fillStyle = iconColor
                                        for (const x of [1, 9]) {
                                            context.beginPath()
                                            context.moveTo(x, 9)
                                            context.lineTo(x + 8, 3)
                                            context.lineTo(x + 8, 15)
                                            context.closePath()
                                            context.fill()
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            objectName: "speedControls"
                            spacing: 2
                            Layout.columnSpan: playbackDock.compact ? 4 : 1
                            Layout.alignment: Qt.AlignHCenter

                            ThemedIconButton {
                                objectName: "slowerButton"
                                icon.source: "qrc:/icons/minus.svg"
                                enabled: window.viewer.playbackSpeed > 0.011
                                ToolTip.visible: hovered
                                ToolTip.text: { raceControls.revision; return qsTr("Slower (%1)").arg(raceControls.keyText("slower")) }
                                onClicked: window.viewer.slower()
                            }
                            Label {
                                id: playbackRate
                                objectName: "speedLabel"
                                Layout.preferredWidth: 46
                                horizontalAlignment: Text.AlignHCenter
                                readonly property real speed: window.viewer.playbackSpeed
                                text: speed >= 1 ? speed + "×" : "1/" + Math.round(1 / speed) + "×"
                                color: speed === 1 ? AppTheme.viewerOverlayText : AppTheme.accent
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                                MouseArea {
                                    id: speedMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: window.viewer.playbackSpeed = 1
                                }
                            }
                            ThemedIconButton {
                                objectName: "fasterButton"
                                icon.source: "qrc:/icons/plus.svg"
                                enabled: window.viewer.playbackSpeed < 49.9
                                ToolTip.visible: hovered
                                ToolTip.text: { raceControls.revision; return qsTr("Faster (%1)").arg(raceControls.keyText("faster")) }
                                onClicked: window.viewer.faster()
                            }
                        }

                        GoToField {
                            objectName: "playbackGoTo"
                            visible: playbackDock.roomForGoTo
                            Layout.fillWidth: true
                            Layout.minimumWidth: 90
                            raceControls: raceControls
                            enabled: window.viewer.runCount > 0
                        }
                    }
                }
            }

            DockPanel {
                id: manualDrivePanel
                objectName: "manualDrivePanel"
                panelId: "manualDrive"
                title: qsTr("Manual driving")
                available: Preferences.viewerVisible
                           && window.viewer.manualDriving

                Rectangle {
                    id: manualDriveStatus
                    objectName: "manualDriveStatus"
                    anchors.fill: parent
                    color: "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 8
                        spacing: 6

                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Manual")
                            color: AppTheme.viewerOverlayText
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }

                        Repeater {
                            model: [
                                { "symbol": "←",
                                  "active": window.viewer.manualLeft },
                                { "symbol": "↑",
                                  "active":
                                      window.viewer.manualAccelerate },
                                { "symbol": "↓",
                                  "active": window.viewer.manualBrake },
                                { "symbol": "→",
                                  "active": window.viewer.manualRight }
                            ]

                            delegate: Rectangle {
                                required property string symbol
                                required property bool active
                                Layout.preferredWidth: 26
                                Layout.preferredHeight: 24
                                radius: 4
                                color: active ? AppTheme.accent
                                              : AppTheme.viewerOverlayControl
                                border.width: 1
                                border.color:
                                    active ? AppTheme.accentBorder
                                           : AppTheme.viewerOverlayBorder

                                Label {
                                    anchors.centerIn: parent
                                    text: symbol
                                    color: active ? AppTheme.textOnAccent
                                                  : AppTheme.viewerOverlayMuted
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                }
                            }
                        }

                        // the way out without knowing the keys
                        ThemedButton {
                            objectName: "stopManualDriveButton"
                            text: qsTr("Stop driving")
                            implicitHeight: 24
                            font.pixelSize: 11
                            ToolTip.visible: hovered
                            ToolTip.text: { raceControls.revision; return qsTr("Ends the drive: it stays in Driven runs. %1 plays the inputs from the start instead.")
                                          .arg(raceControls.keyText("restart")) }
                            onClicked: window.viewer.stopManualDrive()
                        }
                    }
                }
            }

            DockPanel {
                id: attemptsPanel
                objectName: "attemptsPanel"
                panelId: "attempts"
                title: qsTr("Driven runs")
                available: Preferences.viewerVisible
                minimumContentWidth: 200
                // The base inputs before the last Keep, for Undo.
                property string inputsBeforeKeep: ""
                property bool canUndoKeep: false
                readonly property var shown: {
                    const list = window.viewer.attempts
                    for (const item of list) {
                        if (item.id === window.viewer.selectedRunId)
                            return item
                    }
                    return null
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 6

                    Label {
                        Layout.fillWidth: true
                        visible: attemptList.count === 0
                        text: { raceControls.revision; return qsTr("Play the inputs (%1) and press a driving key to take over. Every race you drive is kept here; Keep makes one the base inputs.")
                              .arg(raceControls.keyText("pause")) }
                        wrapMode: Text.WordWrap
                        color: AppTheme.textMuted
                        font.pixelSize: 11
                    }

                    ListView {
                        id: attemptList
                        objectName: "attemptList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 2
                        model: window.viewer.attempts
                        delegate: ThemedItemDelegate {
                            required property var modelData
                            width: ListView.view.width
                            highlighted: modelData.id === window.viewer.selectedRunId
                            text: modelData.name
                                  + " · " + qsTr("from %1").arg(window.raceTimeText(modelData.takeoverMs))
                                  + " · " + (modelData.finished && modelData.finishTimeMs >= 0
                                             ? qsTr("finished %1").arg(window.raceTimeText(modelData.finishTimeMs))
                                             : window.raceTimeText(modelData.live ? window.viewer.durationMs : modelData.endMs))
                                  + " · CP " + modelData.checkpoints
                            font.pixelSize: 12
                            ToolTip.visible: hovered && !modelData.live
                            ToolTip.text: qsTr("Watch it from 2 s before its takeover")
                            onClicked: {
                                if (!modelData.live) {
                                    window.viewer.watchAttempt(modelData.id)
                                    manualInputFocus.forceActiveFocus()
                                }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        ThemedButton {
                            objectName: "keepAttemptButton"
                            text: qsTr("Keep")
                            enabled: attemptsPanel.shown !== null
                                     && !window.controller.running
                                     && !window.controller.extractingReplayInputs
                            onClicked: {
                                attemptsPanel.inputsBeforeKeep = window.controller.baseInputScript
                                // the TAS's base: of every tab on it
                                window.controller.keepInputs(
                                    window.viewer.attemptScript(attemptsPanel.shown.id),
                                    { attempt: attemptsPanel.shown.name })
                                attemptsPanel.canUndoKeep = true
                            }
                        }
                        ThemedButton {
                            objectName: "undoKeepButton"
                            text: qsTr("Undo keep")
                            enabled: attemptsPanel.canUndoKeep
                                     && !window.controller.running
                            onClicked: {
                                window.controller.baseInputScript = attemptsPanel.inputsBeforeKeep
                                attemptsPanel.canUndoKeep = false
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }

            DockPanel {
                id: whiteboardPanel
                objectName: "whiteboardPanel"
                panelId: "whiteboard"
                title: qsTr("Whiteboard")
                available: Preferences.viewerVisible && window.viewer.loaded

                Item {
                    id: whiteboardToolbarHost
                    objectName: "whiteboardToolbarHost"
                    anchors.fill: parent
                }
            }

            DockPanel {
                id: drawingsPanel
                objectName: "drawingsPanel"
                panelId: "drawings"
                title: qsTr("Drawings")
                available: Preferences.viewerVisible
                           && whiteboardOverlay.drawingListOpen
                closeHandler: function() { whiteboardOverlay.drawingListOpen = false }

                Item {
                    id: whiteboardDrawingListHost
                    objectName: "whiteboardDrawingListHost"
                    anchors.fill: parent
                }
            }

            // Base, Target, Passes and Search are panels of their own (each can be
            // docked or floated on its own); Results holds what the search does.

            DockPanel {
                id: basePanel
                objectName: "basePanel"
                panelId: "base"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Base")

                Rectangle {
                    objectName: "settingsPanel"
                    anchors.fill: parent
                    color: AppTheme.panel

                    ScrollView {
                        id: baseScroll
                        objectName: "baseScroll"
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            objectName: "baseWheelRedirector"
                            parent: baseScroll.parent
                            anchors.fill: parent
                            flickable: baseScroll.contentItem
                        }

                        ColumnLayout {
                            width: baseScroll.availableWidth
                            spacing: 14

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 12
                            }

                            ColumnLayout {
                                id: replaySection

                                objectName: "replayInputStatusSection"
                                visible: (!!window.controller.replayInputFailure.reason
                                             || window.controller.replayInputStatusText.length > 0
                                             || window.viewer.replayVerdictText.length > 0)
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 6

                                FailureNotice {
                                    id: replayInputFailureNotice
                                    objectName: "replayInputFailure"
                                    Layout.fillWidth: true
                                    title: qsTr("Input extraction failed")
                                    failure: window.controller.replayInputFailure
                                }

                                Label {
                                    id: replayInputStatusLabel
                                    objectName: "replayInputStatusLabel"
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                             && !(window.controller.replayInputFailure.reason)
                                    text: window.controller.replayInputStatusText
                                    color: text.indexOf(qsTr("failed")) >= 0
                                           || text.indexOf(qsTr("discarded")) >= 0
                                           ? AppTheme.error
                                           : AppTheme.success
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 11
                                }

                                Label {
                                    objectName: "replayVerdictText"
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                    text: window.viewer.replayVerdictText
                                    color: AppTheme.textMuted
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 11
                                }
                            }

                            ConfigurationSection {
                                objectName: "baseInputScriptSection"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Base input script")

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Item {
                                        Layout.fillWidth: true
                                    }

                                    ThemedButton {
                                        id: copyCurrentRaceInputsButton
                                        objectName: "copyCurrentRaceInputsButton"
                                        text: qsTr("Use shown run as base")
                                        enabled: window.viewer.canCopyCurrentInputs
                                                 && !window.controller.running
                                                 && !window.controller.extractingReplayInputs
                                        onClicked: {
                                            window.controller.baseInputScript =
                                                window.viewer.currentInputScript()
                                            baseInputScriptArea.forceActiveFocus()
                                        }
                                    }
                                }

                                // Any length (a run's inputs reach hundreds of
                                // thousands of lines): ScriptEditor draws only
                                // the lines in view.
                                ScrollView {
                                    id: baseInputScriptScroll

                                    objectName: "baseInputScriptScrollView"
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: baseInputScriptEdge.boxHeight
                                    Layout.bottomMargin: -parent.spacing
                                    clip: true
                                    ScrollBar.horizontal.policy:
                                        ScrollBar.AsNeeded
                                    ScrollBar.vertical.policy:
                                        ScrollBar.AsNeeded
                                    background: Rectangle {
                                        color: baseInputScriptArea.enabled ? AppTheme.surface
                                                                           : AppTheme.disabledSurface
                                        border.width: 1
                                        border.color:
                                            window.controller.baseInputScriptError.length
                                            > 0 ? AppTheme.error
                                                : baseInputScriptArea.activeFocus
                                                  ? AppTheme.focus : AppTheme.border
                                        radius: 6
                                    }

                                    ScriptEditor {
                                        id: baseInputScriptArea

                                        readonly property Flickable flickable:
                                            baseInputScriptScroll.contentItem

                                        objectName: "baseInputScriptTextArea"
                                        width: Math.max(baseInputScriptScroll.availableWidth,
                                                        implicitWidth)
                                        height: Math.max(baseInputScriptScroll.availableHeight,
                                                         implicitHeight)
                                        viewport: Qt.rect(flickable.contentX, flickable.contentY,
                                                          flickable.width, flickable.height)
                                        Component.onCompleted: window.showBaseInputScript()
                                        enabled: !window.controller.running
                                                 && !window.controller.extractingReplayInputs
                                        font.family: "monospace"
                                        font.pixelSize: 12
                                        color: enabled ? AppTheme.text
                                                       : AppTheme.disabledText
                                        selectionColor: AppTheme.accent
                                        selectedTextColor: AppTheme.textOnAccent
                                        placeholderText: qsTr("0.00 press up")
                                        placeholderTextColor: AppTheme.textFaint
                                        onActiveFocusChanged: {
                                            if (!activeFocus)
                                                window.commitBaseInputScript()
                                        }
                                        // the cursor kept in view as it moves
                                        onCursorRectangleChanged: {
                                            if (!activeFocus)
                                                return
                                            const r = cursorRectangle
                                            if (r.y < flickable.contentY)
                                                flickable.contentY = r.y
                                            else if (r.y + r.height > flickable.contentY + flickable.height)
                                                flickable.contentY = r.y + r.height - flickable.height
                                            if (r.x < flickable.contentX)
                                                flickable.contentX = Math.max(0, r.x - 20)
                                            else if (r.x + r.width > flickable.contentX + flickable.width)
                                                flickable.contentX = r.x + r.width + 20 - flickable.width
                                        }
                                    }
                                }
                                BoxEdge {
                                    id: baseInputScriptEdge
                                    objectName: "baseInputScriptEdge"
                                    name: "baseInputScript"
                                    usualHeight: 220
                                    box: baseInputScriptScroll
                                }

                                Label {
                                    objectName: "baseInputScriptErrorLabel"
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                    text: window.controller.baseInputScriptError
                                    color: AppTheme.error
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 11
                                }
                                // other tabs on this TAS whose next restart takes this base
                                Label {
                                    objectName: "baseRestartingElsewhereLabel"
                                    Layout.fillWidth: true
                                    visible: window.controller.tasRestartingInOtherTabs.length > 0
                                    text: window.controller.tasRestartingInOtherTabs.length === 1
                                          ? qsTr("Tab %1 is searching this TAS: its next restart searches from this base.")
                                                .arg(window.controller.tasRestartingInOtherTabs[0])
                                          : qsTr("Tabs %1 are searching this TAS: their next restarts search from this base.")
                                                .arg(window.controller.tasRestartingInOtherTabs.join(", "))
                                    color: AppTheme.warning
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 11
                                }
                            }

                            ColumnLayout {
                                id: appearanceControls

                                objectName: "appearanceControls"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Label {
                                        Layout.fillWidth: true
                                        text: qsTr("Preferences")
                                        color: AppTheme.textMuted
                                        font.pixelSize: 11
                                    }
                                }

                                SteeringUnits {}
                                TimeUnits {}
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: targetPanel
                objectName: "targetPanel"
                panelId: "target"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Target")

                Rectangle {
                    enabled: !window.setupsEditing

                    SetupsEditingCover {
                        visible: window.setupsEditing
                    }

                    anchors.fill: parent
                    color: AppTheme.panel

                    ScrollView {
                        id: targetScroll
                        objectName: "targetScroll"
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            objectName: "targetWheelRedirector"
                            parent: targetScroll.parent
                            anchors.fill: parent
                            flickable: targetScroll.contentItem
                        }

                        ColumnLayout {
                            width: targetScroll.availableWidth
                            spacing: 14

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 12
                            }

                            ConfigurationSection {
                                objectName: "evaluationSection"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Evaluation")

                                Label {
                                    objectName: "heldSearchFeatureNotice"
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                    text: window.controller.releaseHoldNotice
                                    color: AppTheme.error
                                    wrapMode: Text.WordWrap
                                }

                                AlgorithmSelector {
                                    id: voiceTarget
                                    objectName: "evaluationTargetSelector"
                                    Layout.fillWidth: true
                                    title: qsTr("Target")
                                    comboObjectName: "evaluationTargetCombo"
                                    iconMode: true
                                    savedTargets: true
                                    options: window.controller.evaluationTargetOptions
                                    selectedId: window.controller.evaluationTargetId
                                    controller: window.controller
                                    viewer: window.viewer
                                    viewport: viewport
                                    onSelectionRequested: id =>
                                        window.controller.evaluationTargetId = id
                                }
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: conditionsPanel
                objectName: "conditionsPanel"
                panelId: "conditions"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Conditions")

                Rectangle {
                    enabled: !window.setupsEditing

                    SetupsEditingCover {
                        visible: window.setupsEditing
                    }

                    anchors.fill: parent
                    color: AppTheme.panel

                    ScrollView {
                        id: conditionsScroll
                        objectName: "conditionsScroll"
                        anchors.fill: parent
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            objectName: "conditionsWheelRedirector"
                            parent: conditionsScroll.parent
                            anchors.fill: parent
                            flickable: conditionsScroll.contentItem
                        }

                        ColumnLayout {
                            width: conditionsScroll.availableWidth
                            spacing: 14

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 12
                            }

                            ConfigurationSection {
                                objectName: "conditionsSection"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Rules")

                                ConditionsEditor {
                                    id: voiceConditions
                                    controller: window.controller
                                    locked: window.setupsEditing
                                }
                            }

                            ConfigurationSection {
                                objectName: "antiTriggersSection"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Anti-triggers")

                                Label {
                                    // (compact hides the section's own title)
                                    visible: Density.compact
                                    text: qsTr("Anti-triggers")
                                    color: AppTheme.textMuted
                                    font.pixelSize: 11
                                }
                                AntiTriggersEditor {
                                    id: voiceAntiTriggers
                                    objectName: "antiTriggersEditor"
                                    controller: window.controller
                                    viewer: window.viewer
                                    locked: window.setupsEditing
                                }
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: triggersPanel
                objectName: "triggersPanel"
                panelId: "triggers"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Triggers")

                TriggersPanel {
                    anchors.fill: parent
                    enabled: !window.setupsEditing
                    controller: window.controller
                    viewer: window.viewer
                    viewport: viewport
                }
            }

            DockPanel {
                id: passesPanel
                objectName: "passesPanel"
                panelId: "passes"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Passes")

                Rectangle {
                    enabled: !window.setupsEditing

                    SetupsEditingCover {
                        visible: window.setupsEditing
                    }

                    anchors.fill: parent
                    color: AppTheme.panel

                    ColumnLayout {
                        id: passesTop
                        anchors.top: parent.top
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: 20
                        spacing: 8

                        ModifierPassControls {
                            id: passTools
                            Layout.fillWidth: true
                            composition: modifierComposition
                        }
                    }

                    ScrollView {
                        id: passesScroll
                        objectName: "passesScroll"
                        anchors.top: passesTop.bottom
                        anchors.topMargin: 4
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            objectName: "passesWheelRedirector"
                            parent: passesScroll.parent
                            anchors.fill: parent
                            flickable: passesScroll.contentItem
                        }

                        ColumnLayout {
                            width: passesScroll.availableWidth
                            spacing: 14

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 4
                            }

                            ConfigurationSection {
                                objectName: "modifierSection"
                                visible: window.controller.modifierPasses.length > 0
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Pass settings")

                                ModifierComposition {
                                    id: modifierComposition
                                    objectName: "modifierComposition"
                                    Layout.fillWidth: true
                                    onPassActivated: passesScroll.contentItem.contentY = 0
                                    controller: window.controller
                                    viewer: window.viewer
                                    options: window.controller.modifierOptions
                                    passes: window.controller.modifierPasses
                                }
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: searchPanel
                objectName: "searchPanel"
                panelId: "search"
                // (its rows are made to fit from this width)
                minimumContentWidth: 280
                title: qsTr("Search")

                Rectangle {
                    enabled: !window.setupsEditing

                    SetupsEditingCover {
                        visible: window.setupsEditing
                    }

                    anchors.fill: parent
                    color: AppTheme.panel

                    ScrollView {
                        id: searchScroll
                        objectName: "searchScroll"
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            objectName: "searchWheelRedirector"
                            parent: searchScroll.parent
                            anchors.fill: parent
                            flickable: searchScroll.contentItem
                        }

                        ColumnLayout {
                            width: searchScroll.availableWidth
                            spacing: 14

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 12
                            }

                            // ready setups and this tab's setup as a code
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 8
                                Item { Layout.fillWidth: true }
                                ThemedButton {
                                    id: builtInSetupsButton
                                    objectName: "builtInSetupsButton"
                                    text: qsTr("Setups")
                                    icon.source: "qrc:/icons/chevron-down.svg"
                                    enabled: !window.controller.running
                                    onClicked: builtInSetupsPopup.popup(builtInSetupsButton, 0, builtInSetupsButton.height + 4)
                                    GlassMenu {
                                        id: builtInSetupsPopup
                                        objectName: "builtInSetupsPopup"
                                        width: 340
                                        // yours, then the built-in ones shown
                                        Repeater {
                                            model: window.setups ? window.setups.menuSetups : []
                                            delegate: ThemedMenuItem {
                                                required property var modelData
                                                objectName: "setupMenuItem_" + modelData.id
                                                implicitHeight: setupText.implicitHeight + 12
                                                contentItem: Column {
                                                    id: setupText
                                                    spacing: 1
                                                    Label {
                                                        width: parent.width
                                                        text: modelData.name
                                                        color: AppTheme.text
                                                    }
                                                    Label {
                                                        width: parent.width
                                                        visible: text.length > 0
                                                        text: modelData.description
                                                        color: AppTheme.textMuted
                                                        font.pixelSize: 11
                                                        wrapMode: Text.WordWrap
                                                    }
                                                }
                                                onTriggered: window.setups.use(modelData.id, window.tabs.currentIndex)
                                            }
                                        }
                                        MenuSeparator {}
                                        ThemedMenuItem {
                                            objectName: "manageSetupsMenuItem"
                                            text: qsTr("Manage setups...")
                                            onTriggered: setupsDialog.open()
                                        }
                                        ThemedMenuItem {
                                            objectName: "copySettingsCodeButton"
                                            text: qsTr("Copy settings code")
                                            onTriggered: window.shareCodes.copySettingsCodeOfTab(window.tabs.currentIndex)
                                        }
                                    }
                                }
                            }

                            // how it searches: one tile each, its settings under them
                            ColumnLayout {
                                objectName: "searchSection"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 8

                                AlgorithmSelector {
                                    id: voiceAlgorithm
                                    objectName: "searchAlgorithmSelector"
                                    Layout.fillWidth: true
                                    iconMode: true
                                    comboObjectName: "searchAlgorithmCombo"
                                    settingsAsSubmenu: true
                                    options: window.controller.searchAlgorithmOptions
                                    selectedId: window.controller.searchAlgorithmId
                                    controller: window.controller
                                    onSelectionRequested: id =>
                                        window.controller.searchAlgorithmId = id
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 6

                                Label {
                                    objectName: "computeModuleStatus"
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                    text: window.updater ? window.updater.computeStatus : ""
                                    color: AppTheme.textMuted
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 11
                                }

                                SearchDevices {
                                    id: voiceSearchDevices
                                    objectName: "searchDevices"
                                    Layout.fillWidth: true
                                    Layout.topMargin: 6
                                    controller: window.controller
                                }

                                // where searched runs end (the gold mark, dragged) and how far
                                // previews run on after it (hatched)
                                WindowTrack {
                                    objectName: "searchEndBar"
                                    property string helpId: "search.horizon"
                                    Layout.fillWidth: true
                                    Layout.topMargin: 6
                                    Layout.preferredHeight: 26
                                    endOnly: true
                                    viewer: window.viewer
                                    fromMs: 0
                                    toMs: Number(window.controller.simulationHorizonMs) || 0
                                    previewMs: Math.max(0, window.controller.previewEndMs)
                                    color: AppTheme.accent
                                    enabled: !window.controller.running
                                    onEdited: (fromMs, toMs) => window.controller.simulationHorizonMs = String(toMs)
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    DurationField {
                                        Layout.fillWidth: true
                                        id: horizonField
                                        objectName: "simulationHorizonSettings"
                                        fieldObjectName: "simulationHorizonField"
                                        label: qsTr("Search end")
                                        helpId: "search.horizon"
                                        value: window.controller.simulationHorizonMs
                                        running: window.controller.running
                                        minimum: 10
                                        captureVisible: true
                                        captureEnabled: window.viewer.loaded
                                        captureValue: String(Math.max(
                                            window.viewer.tickDurationMs,
                                            window.viewer.currentTick
                                            * window.viewer.tickDurationMs))
                                        captureToolTip: qsTr("Set horizon to now (10 ms tick)")
                                        maximum: 2147481040
                                        liveScrub: false
                                        onEdited: value =>
                                            window.controller.simulationHorizonMs = value
                                        // the windows or the target's time go past it
                                        leading: ThemedButton {
                                            objectName: "extendSearchHorizonButton"
                                            visible: window.controller.requiredSimulationHorizonMs >
                                                     Number(window.controller.simulationHorizonMs)
                                            enabled: !window.controller.running
                                            implicitHeight: 28
                                            leftPadding: 8
                                            rightPadding: 8
                                            text: qsTr("Extend")
                                            font.pixelSize: 12
                                            ToolTip.visible: hovered
                                            ToolTip.delay: 400
                                            ToolTip.text: qsTr("Extend the search end to %1: a window or the target's time goes past it").arg(
                                                DurationDisplay.text(window.controller.requiredSimulationHorizonMs, DurationDisplay.unit))
                                            onClicked: window.controller.extendSimulationHorizon()
                                        }
                                    }
                                    WindowChainButton {
                                        Layout.alignment: Qt.AlignTop
                                        controller: window.controller
                                        chainKey: "searchEnd"
                                        label: qsTr("Search end")
                                        running: window.controller.running
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    // after the base's last input (a time after it), or to a time
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2
                                        DurationField {
                                            Layout.fillWidth: true
                                            objectName: "previewExtentSettings"
                                            fieldObjectName: "previewExtentField"
                                            label: qsTr("Preview extent")
                                            helpId: "search.previewExtent"
                                            value: window.controller.previewExtentAfterInputs
                                                   ? window.controller.previewExtentAfterMs
                                                   : window.controller.previewExtentMs
                                            minimum: window.controller.previewExtentAfterInputs ? 0 : 10
                                            maximum: 2147481040
                                            liveScrub: false
                                            onEdited: value => {
                                                if (window.controller.previewExtentAfterInputs)
                                                    window.controller.previewExtentAfterMs = value
                                                else
                                                    window.controller.previewExtentMs = value
                                            }
                                        }
                                        ChoiceStrip {
                                            stripObjectName: "previewExtentModeCombo"
                                            helpId: "search.previewExtent"
                                            Layout.fillWidth: true
                                            options: [
                                                { label: qsTr("After the last input"), value: "after" },
                                                { label: qsTr("To a time"), value: "time" }
                                            ]
                                            value: window.controller.previewExtentAfterInputs ? "after" : "time"
                                            onSelected: value => {
                                                if (value === "after") {
                                                    window.controller.previewExtentAfterInputs = true
                                                } else if (window.controller.previewEndMs >= 10) {
                                                    // the time it reaches now, kept
                                                    window.controller.previewExtentMs = String(window.controller.previewEndMs)
                                                } else {
                                                    window.controller.previewExtentAfterInputs = false
                                                }
                                            }
                                        }
                                    }
                                    WindowChainButton {
                                        Layout.alignment: Qt.AlignTop
                                        controller: window.controller
                                        chainKey: "previewExtent"
                                        label: qsTr("Preview extent")
                                        running: window.controller.running
                                    }
                                }
                                // rarely changed, folded so it isn't by accident
                                MoreFold {
                                    title: qsTr("Advanced")
                                    foldObjectName: "searchAdvancedFold"
                                    summary: window.controller.randomizeSeedsOnStart ? "" : qsTr("same seeds on each Start")

                                    ThemedCheckBox {
                                        id: randomSeedsControl
                                        objectName: "randomizeSeedsOnStartCheckBox"
                                        text: qsTr("New pass seeds on each Start")
                                        checked: window.controller.randomizeSeedsOnStart
                                        enabled: !window.controller.running
                                        onToggled:
                                            window.controller.randomizeSeedsOnStart =
                                                checked
                                    }
                                }

                            }

                            // when it starts over from the base
                            AutoRestartSettings {
                                id: restartControls
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                controller: window.controller
                                locked: window.setupsEditing
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: liveTasPanel
                objectName: "liveTasPanel"
                panelId: "liveTas"
                title: qsTr("TAS together")
                available: window.together !== null
                minimumContentWidth: 340

                DeferredDockBody {
                    anchors.fill: parent
                    presented: liveTasPanel.onTop
                    available: window.together !== null
                    sourceComponent: LiveTasPanel {
                        together: window.together
                        tabs: window.tabs
                        remote: window.remote
                        onJumpTo: position => window.goToPosition(position)
                        onEndRequested: endSessionDialog.open()
                    }
                }
            }

            DockPanel {
                id: searchControlsPanel
                objectName: "searchControlsPanel"
                panelId: "searchControls"
                title: qsTr("Search controls")
                minimumContentWidth: 180
                minimumContentHeight: searchControls.implicitHeight + 10

                ColumnLayout {
                    id: searchControls
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.topMargin: 5
                    anchors.bottomMargin: 5
                    spacing: 3

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        ThemedButton {
                            id: searchStartControl
                            objectName: "startSearchButton"
                            Layout.fillWidth: true
                            text: qsTr("Start")
                            highlighted: true
                            enabled: window.controller.canStart && !window.setupsEditing
                            // Include a focused Base draft, and keep a manual
                            // drive as an attempt before launching search.
                            onClicked: {
                                if (window.viewer.manualDriving)
                                    window.viewer.stopManualDrive()
                                window.commitBaseInputScript()
                                window.controller.startSearch()
                            }
                        }

                        ThemedButton {
                            id: searchStopControl
                            objectName: "stopSearchButton"
                            Layout.fillWidth: true
                            text: window.controller.stopping ? qsTr("Stopping...") : qsTr("Stop")
                            enabled: window.controller.running && !window.controller.stopping
                            onClicked: window.controller.stopSearch()
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        visible: window.controller.validationMessage.length > 0 && !window.controller.running

                        // a warning with one clear answer
                        ThemedButton {
                            objectName: "fixValidationButton"
                            readonly property var fix: window.controller.validationFix
                            visible: Object.keys(fix).length > 0
                            implicitHeight: 28
                            leftPadding: 8
                            rightPadding: 8
                            text: qsTr("Fix")
                            font.pixelSize: 12
                            ToolTip.visible: hovered
                            ToolTip.delay: 400
                            ToolTip.text: (fix.horizonMs ?? 0) > 0
                                ? qsTr("Extend the search end to %1, where the target ends").arg(
                                      DurationDisplay.text(fix.horizonMs, DurationDisplay.unit))
                                : qsTr("Search on this computer's CPU alone")
                            onClicked: window.controller.applyValidationFix()
                        }

                        Label {
                            Layout.fillWidth: true
                            objectName: "searchValidationMessage"
                            text: window.controller.validationMessage
                            color: AppTheme.error
                            elide: Text.ElideRight
                            font.pixelSize: 12
                            HoverHandler { id: validationHover }
                            ToolTip.visible: validationHover.hovered
                            ToolTip.delay: 400
                            ToolTip.text: text
                        }
                    }
                }
            }

            DockPanel {
                id: resultsPanel
                objectName: "resultsPanel"
                panelId: "results"
                title: qsTr("Results")

                Rectangle {
                    anchors.fill: parent
                    color: AppTheme.panel

                    ScrollView {
                        id: resultsScroll
                        objectName: "resultsScroll"
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                        PanelWheelRedirector {
                            id: settingsWheelRedirector
                            objectName: "settingsWheelRedirector"
                            parent: resultsScroll.parent
                            anchors.fill: parent
                            flickable: resultsScroll.contentItem
                        }

                        ColumnLayout {
                            width: resultsScroll.availableWidth
                            spacing: 10

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 12
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                ThemedButton {
                                    id: evaluateBaseControl
                                    objectName: "evaluateBaseButton"
                                    text: qsTr("Evaluate base")
                                    icon.source: "qrc:/icons/gauge.svg"
                                    enabled: window.controller.canEvaluateBase && !window.setupsEditing
                                    // (what is typed in the base counts, however the click took the keyboard)
                                    onClicked: {
                                        window.commitBaseInputScript()
                                        window.controller.evaluateBase()
                                    }
                                }
                                ThemedButton {
                                    visible: window.controller.evaluatingBase
                                    text: qsTr("Cancel")
                                    onClicked: window.controller.cancelBaseEvaluation()
                                }
                            }

                            // what the search would try: the base's score and the best of a few attempts
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 8
                                ThemedCheckBox {
                                    id: previewAttemptsControl
                                    objectName: "previewAttemptsCheckBox"
                                    text: qsTr("Preview")
                                    checked: window.attemptPreview ? window.attemptPreview.enabled : false
                                    onToggled: window.attemptPreview.enabled = checked
                                }
                                Label {
                                    objectName: "attemptPreviewText"
                                    Layout.fillWidth: true
                                    text: window.attemptPreviewText
                                    color: AppTheme.textMuted
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    HoverHandler { id: previewTextHover }
                                    ToolTip.visible: previewTextHover.hovered && truncated
                                    ToolTip.text: text
                                }
                            }

                            FailureNotice {
                                objectName: "baseEvaluationFailure"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                title: qsTr("Base evaluation failed")
                                failure: window.controller.baseEvaluationResult.failure
                                         ?? ({})
                            }

                            ThemedTextArea {
                                objectName: "baseEvaluationResult"
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                visible: text.length > 0
                                         && !window.controller.baseEvaluationResult.failure
                                readOnly: true
                                selectByMouse: true
                                wrapMode: TextEdit.Wrap
                                textFormat: TextEdit.PlainText
                                text: window.controller.baseEvaluationText
                                color: AppTheme.text
                                font.pixelSize: 12
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 1
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                color: AppTheme.border
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 20
                                Layout.rightMargin: 20
                                spacing: 8

                                Label {
                                    Layout.fillWidth: true
                                    text: window.controller.statusText
                                    font.weight: Font.Medium
                                    wrapMode: Text.WordWrap
                                }

                                Label {
                                    objectName: "searchBaseBehindLabel"
                                    Layout.fillWidth: true
                                    visible: window.controller.searchBaseBehind
                                    // who changed it: this tab, another tab, or elsewhere
                                    readonly property string changedBy: {
                                        const session = window.tabs.current
                                        const lineage = visible && session && session.tas ? session.tas.lineage : []
                                        const last = lineage.length > 0 ? lineage[lineage.length - 1] : null
                                        if (!last) return qsTr("The TAS's base changed")
                                        if (last.tabId === session.id) return qsTr("This tab changed the TAS's base")
                                        return (last.tabName ?? "").length > 0 ? qsTr("Tab %1 changed the TAS's base").arg(last.tabName)
                                                                               : qsTr("The TAS's base changed")
                                    }
                                    text: window.controller.autoRestarts
                                          ? qsTr("%1: the next restart searches from it.").arg(changedBy)
                                          : qsTr("%1: this search goes on from the base it started with; start again to search from the new one.").arg(changedBy)
                                    color: AppTheme.warning
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }

                                RowLayout {
                                    id: searchMetricsRow

                                    objectName: "searchMetricsRow"
                                    Layout.fillWidth: true
                                    visible: window.controller.liveMetricsVisible
                                    spacing: 6

                                    Rectangle {
                                        id: voiceAttempts
                                        objectName: "iterationsMetricCard"
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        Layout.preferredHeight: 46
                                        radius: 7
                                        color: AppTheme.surfaceRaised
                                        border.width: 1
                                        border.color: AppTheme.border
                                        clip: true

                                        ToolTip.visible: iterationCountMouse.containsMouse
                                        ToolTip.text: window.controller.iterationCountExactText
                                        MouseArea {
                                            id: iterationCountMouse
                                            anchors.fill: parent
                                            acceptedButtons: Qt.RightButton
                                            hoverEnabled: true
                                            onClicked: iterationCountMenu.popup()
                                        }
                                        GlassMenu {
                                            id: iterationCountMenu
                                            ThemedMenuItem {
                                                text: qsTr("Copy exact attempt count")
                                                onTriggered: {
                                                    iterationCountClipboard.selectAll()
                                                    iterationCountClipboard.copy()
                                                }
                                            }
                                        }
                                        TextEdit {
                                            id: iterationCountClipboard
                                            visible: false
                                            text: window.controller.iterationCountRawText
                                        }

                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.margins: 5
                                            spacing: 1

                                            Label {
                                                Layout.fillWidth: true
                                                text: qsTr("Attempts")
                                                color: AppTheme.textMuted
                                                font.pixelSize: 10
                                                horizontalAlignment: Text.AlignHCenter
                                            }

                                            Label {
                                                objectName: "iterationsMetricValue"
                                                Layout.fillWidth: true
                                                text: window.controller.iterationCountText
                                                color: AppTheme.text
                                                font.family: "monospace"
                                                font.pixelSize: 13
                                                font.weight: Font.DemiBold
                                                horizontalAlignment: Text.AlignHCenter
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }

                                    Rectangle {
                                        objectName: "throughputMetricCard"
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        Layout.preferredHeight: 46
                                        radius: 7
                                        color: AppTheme.surfaceRaised
                                        border.width: 1
                                        border.color: AppTheme.border
                                        clip: true

                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.margins: 5
                                            spacing: 1

                                            Label {
                                                Layout.fillWidth: true
                                                text: qsTr("Attempts per second")
                                                color: AppTheme.textMuted
                                                font.pixelSize: 10
                                                horizontalAlignment: Text.AlignHCenter
                                            }

                                            Label {
                                                objectName: "throughputMetricValue"
                                                Layout.fillWidth: true
                                                text: window.controller.throughputText
                                                color: AppTheme.text
                                                font.family: "monospace"
                                                font.pixelSize: 13
                                                font.weight: Font.DemiBold
                                                horizontalAlignment: Text.AlignHCenter
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }

                                    Rectangle {
                                        objectName: "elapsedMetricCard"
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        Layout.preferredHeight: 46
                                        radius: 7
                                        color: AppTheme.surfaceRaised
                                        border.width: 1
                                        border.color: AppTheme.border
                                        clip: true

                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.margins: 5
                                            spacing: 1

                                            Label {
                                                Layout.fillWidth: true
                                                text: qsTr("Elapsed")
                                                color: AppTheme.textMuted
                                                font.pixelSize: 10
                                                horizontalAlignment: Text.AlignHCenter
                                            }

                                            Label {
                                                objectName: "elapsedMetricValue"
                                                Layout.fillWidth: true
                                                text: window.controller.elapsedText
                                                color: AppTheme.text
                                                font.family: "monospace"
                                                font.pixelSize: 12
                                                font.weight: Font.DemiBold
                                                horizontalAlignment: Text.AlignHCenter
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }
                                }

                                ProgressBar {
                                    Layout.fillWidth: true
                                    from: 0
                                    to: 1
                                    value: window.controller.progressValue
                                    indeterminate:
                                        window.controller.progressIndeterminate
                                }

                                FailureNotice {
                                    objectName: "searchFailure"
                                    Layout.fillWidth: true
                                    failure: window.controller.statusText
                                                     === qsTr("Search failed")
                                             ? window.controller.failureDiagnostic
                                             : ({})
                                    onKeepInputs: function(script) {
                                        window.controller.keepInputs(script, { search: "gpu-parity" })
                                    }
                                }

                                SearchInputs {
                                    id: searchInputs
                                    Layout.fillWidth: true
                                    controller: window.controller
                                    shareCodes: window.shareCodes
                                    tabIndex: window.tabs.currentIndex
                                }
                            }

                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 16
                            }
                        }
                    }
                }
            }

            DockPanel {
                id: historyDockPanel
                objectName: "historyDockPanel"
                panelId: "history"
                title: qsTr("History")
                minimumContentWidth: 280
                minimumContentHeight: 160

                HistoryPanel {
                    id: historyPanel
                    Component.onCompleted: window.localControl?.bindHistoryPanel(historyPanel)
                    anchors.fill: parent
                    tabs: window.tabs
                    controller: window.controller
                    viewer: window.viewer
                    together: window.together
                }
            }

            DockPanel {
                id: tasesDockPanel
                objectName: "tasesDockPanel"
                panelId: "tases"
                title: qsTr("TASes")
                minimumContentWidth: 220
                minimumContentHeight: 120

                TasesPanel {
                    anchors.fill: parent
                    tabs: window.tabs
                    controller: window.controller
                    viewer: window.viewer
                    onShowHistory: tasId => {
                        historyPanel.showTas(tasId)
                        dockSpace.setOpen("history", true)
                        const group = dockSpace.layout.groupOf("history")
                        dockSpace.layout.setCurrent(group, "history")
                    }
                }
            }

            DockPanel {
                id: helpPanel
                objectName: "helpPanel"
                panelId: "help"
                title: qsTr("Help")

                HelpPanel {
                    anchors.fill: parent
                }
            }

            DockPanel {
                id: codePanel
                objectName: "codePanel"
                panelId: "code"
                title: qsTr("Code")
                onOnTopChanged: window.updateSimulationDebugger()

                // Same wheel steps in the source tree and code as in the
                // other panels; elsewhere the wheel does nothing.
                PanelWheelRedirector {
                    objectName: "codeWheelRedirector"
                    anchors.fill: parent
                    flickable: codeWheelSink
                }
                Flickable {
                    id: codeWheelSink
                    width: 0
                    height: 0
                    interactive: false
                }

                DeferredDockBody {
                    anchors.fill: parent
                    anchors.margins: 12
                    presented: codePanel.onTop
                    sourceComponent: SimulationDebuggerPanel {
                        objectName: "simulationDebuggerPanel"
                        expanded: window.codeEditorExpanded
                        viewer: window.viewer
                        onExpansionRequested: function(expanded) {
                            window.codeEditorExpanded = expanded
                        }
                    }
                }
            }
        }

        TabStrip {
            id: tabStrip
            y: window.menuBarHeight
            width: parent.width
            height: window.tabBarHeight
            tabs: window.tabs
            commandWidth: localVoiceBar.visible ? localVoiceBar.implicitWidth : 0
            backdropOrigin: Qt.point(-raceBackdrop.x,
                                     window.menuBarHeight * AppTheme.zoom - raceBackdrop.y)
            onCloseRequested: index => window.closeTab(index)
        }

        GlassMenuBar {
            id: menuBar
            objectName: "mainMenuBar"
            width: parent.width
            height: window.menuBarHeight
            backdropOrigin: Qt.point(-raceBackdrop.x, -raceBackdrop.y)

            GlassMenu {
                id: fileMenu
                objectName: "fileMenu"
                onClosed: window.voiceComparisonMenuOwned=false
                title: qsTr("&File")

                ThemedMenuItem {
                    objectName: "newTabMenuItem"
                    text: qsTr("New tab")
                    shortcutText: "Ctrl+T"
                    onTriggered: window.tabs.newTab()
                }
                ThemedMenuItem {
                    objectName: "closeTabMenuItem"
                    text: qsTr("Close tab")
                    shortcutText: "Ctrl+W"
                    onTriggered: window.closeTab(window.tabs.currentIndex)
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "openMapMenuItem"
                    text: window.viewer.loading ? qsTr("Loading map...")
                                                : qsTr("Open map or replay...")
                    shortcutText: "Ctrl+O"
                    enabled: window.canOpenMap
                    onTriggered: window.openMapOrReplay()
                }
                ThemedMenuItem {
                    objectName: "packsFolderMenuItem"
                    text: qsTr("Set packs folder...")
                    enabled: !window.controller.running
                             && !window.controller.extractingReplayInputs
                    onTriggered: packsDialog.open()
                }
                ThemedMenuItem {
                    objectName: "extractInputsMenuItem"
                    text: window.controller.extractingReplayInputs
                          ? qsTr("Extracting...")
                          : qsTr("Extract inputs from replay")
                    enabled: window.canExtractInputs
                    onTriggered: window.extractInputs()
                }
                ThemedMenuItem {
                    objectName: "compareReplayMenuItem"
                    text: window.viewer.comparisonLoading ? qsTr("Loading the comparison car...")
                                                          : qsTr("Compare with a replay...")
                    enabled: window.viewer.loaded && !window.viewer.loading
                             && !window.viewer.comparisonLoading
                    onTriggered: window.pickComparisonReplay()
                }
                ThemedMenuItem {
                    id: compareInputsMenuItem
                    objectName: "compareInputsMenuItem"
                    text: qsTr("Compare with inputs…")
                    enabled: window.viewer.loaded && !window.viewer.loading && !window.viewer.comparisonLoading
                    onTriggered: window.openComparisonInputs()
                }
                ThemedMenuItem {
                    objectName: "removeComparisonMenuItem"
                    visible: window.viewer.comparisonName.length > 0
                    height: visible ? implicitHeight : 0
                    text: qsTr("Remove the comparison car")
                    onTriggered: window.viewer.removeComparison()
                }
                ThemedMenuItem {
                    objectName: "exportVideoMenuItem"
                    visible: videoExportDialog.exporter.available
                    height: visible ? implicitHeight : 0
                    text: videoExportDialog.exporter.running
                          ? qsTr("Exporting to MP4...")
                          : qsTr("Export to MP4...")
                    enabled: window.viewer.loaded
                    onTriggered: videoExportDialog.open()
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "quitMenuItem"
                    text: qsTr("Quit")
                    shortcutText: "Ctrl+Q"
                    onTriggered: window.close()
                }
            }

            GlassMenu {
                id: editMenu
                objectName: "editMenu"
                title: qsTr("&Edit")

                ThemedMenuItem {
                    objectName: "localCommandMenuItem"
                    text: qsTr("Local commands…")
                    shortcutText: { raceControls.revision; return raceControls.keyText("commandPalette") }
                    enabled: window.canOpenCommands
                    onTriggered: localPalette.open()
                }
                ThemedMenuItem {
                    objectName: "localVoiceMenuItem"
                    visible: !!window.localVoice
                    text: qsTr("Voice options (Experimental)…")
                    enabled: localVoiceBar.available && !localVoiceBar.canCancel
                    onTriggered: localVoiceBar.openOptions()
                }
                MenuSeparator {}

                ThemedMenuItem {
                    objectName: "undoMenuItem"
                    text: qsTr("Undo")
                    shortcutText: "Ctrl+Z"
                    enabled: window.canUndoEdit
                    onTriggered: window.undoEdit()
                }
                ThemedMenuItem {
                    objectName: "redoMenuItem"
                    text: qsTr("Redo")
                    shortcutText: "Ctrl+Shift+Z"
                    enabled: window.canRedoEdit
                    onTriggered: window.redoEdit()
                }
                MenuSeparator {}
                ThemedMenuItem {
                    text: qsTr("Cut")
                    shortcutText: "Ctrl+X"
                    enabled: window.lastTextEditor !== null
                    onTriggered: window.editText("cut")
                }
                ThemedMenuItem {
                    text: qsTr("Copy")
                    shortcutText: "Ctrl+C"
                    enabled: window.lastTextEditor !== null
                    onTriggered: window.editText("copy")
                }
                ThemedMenuItem {
                    text: qsTr("Paste")
                    shortcutText: "Ctrl+V"
                    enabled: window.lastTextEditor !== null
                    onTriggered: window.editText("paste")
                }
                ThemedMenuItem {
                    text: qsTr("Select all")
                    shortcutText: "Ctrl+A"
                    enabled: window.lastTextEditor !== null
                    onTriggered: window.editText("selectAll")
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "pasteCodeMenuItem"
                    text: qsTr("Paste code")
                    onTriggered: window.shareCodes.pasteClipboard()
                }
                ThemedMenuItem {
                    objectName: "copyRunCodeMenuItem"
                    text: qsTr("Share run")
                    enabled: window.session.tas !== null && window.session.tas.stored
                    onTriggered: window.shareCodes.copyRunCodeOfTas(window.session.tas.id)
                }
                ThemedMenuItem {
                    objectName: "copySettingsCodeMenuItem"
                    text: qsTr("Copy settings code")
                    onTriggered: window.shareCodes.copySettingsCodeOfTab(window.tabs.currentIndex)
                }
                GlassMenu {
                    objectName: "builtInSetupsMenu"
                    title: qsTr("Setups")
                    Repeater {
                        model: window.setups ? window.setups.menuSetups : []
                        delegate: ThemedMenuItem {
                            required property var modelData
                            text: modelData.name
                            enabled: !window.controller.running && !window.setupsEditing
                            ToolTip.visible: hovered && modelData.description.length > 0
                            ToolTip.delay: 400
                            ToolTip.text: modelData.description
                            onTriggered: window.setups.use(modelData.id, window.tabs.currentIndex)
                        }
                    }
                    MenuSeparator {}
                    ThemedMenuItem {
                        objectName: "manageSetupsEditMenuItem"
                        text: qsTr("Manage setups...")
                        onTriggered: setupsDialog.open()
                    }
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "preferencesMenuItem"
                    text: qsTr("Preferences...")
                    onTriggered: preferencesDialog.open()
                }
            }

            GlassMenu {
                id: viewMenu
                objectName: "viewMenu"
                title: qsTr("&View")

                // Keep View and its shortcuts live. Its dock submenus are
                // user-interface objects, not the dock model; make their
                // shells on first opening, sorted by their visible labels.
                onAboutToShow: panelMenuList.active = true
                Instantiator {
                    id: panelMenuList
                    active: false
                    model: [
                        {key: "inputs", label: qsTr("Inputs")},
                        {key: "graphics", label: qsTr("Graphics")},
                        {key: "base", label: qsTr("Base")},
                        {key: "target", label: qsTr("Target")},
                        {key: "conditions", label: qsTr("Conditions")},
                        {key: "triggers", label: qsTr("Triggers")},
                        {key: "passes", label: qsTr("Passes")},
                        {key: "search", label: qsTr("Search")},
                        {key: "searchControls", label: qsTr("Search controls")},
                        {key: "results", label: qsTr("Results")},
                        {key: "history", label: qsTr("History")},
                        {key: "tases", label: qsTr("TASes")},
                        {key: "code", label: qsTr("Code")},
                        {key: "race", label: qsTr("Race view")},
                        {key: "camera", label: qsTr("Camera")},
                        {key: "telemetry", label: qsTr("Scripted telemetry")},
                        {key: "splits", label: qsTr("Splits")},
                        {key: "speedometer", label: qsTr("Speedometer")},
                        {key: "gearRevs", label: qsTr("Gear and revs")},
                        {key: "playback", label: qsTr("Playback")},
                        {key: "manualDrive", label: qsTr("Manual driving")},
                        {key: "attempts", label: qsTr("Driven runs")},
                        {key: "whiteboard", label: qsTr("Whiteboard")},
                        {key: "liveTas", label: qsTr("TAS together")},
                        {key: "help", label: qsTr("Help")}
                    ].sort((a, b) => a.label.localeCompare(b.label))
                    delegate: PanelMenu {
                        required property var modelData
                        panelId: modelData.key
                        title: modelData.label
                    }
                    onObjectAdded: (index, menu) => viewMenu.insertMenu(index, menu)
                    // Instantiator owns the submenu and destroys it. Detach
                    // without asking Menu to delete the same QObject.
                    onObjectRemoved: (index, menu) => {
                        // A translated label can change the sorted model.
                        // Remove by identity in case rows have shifted.
                        for (let row = 0; row < viewMenu.count; ++row) {
                            if (viewMenu.menuAt(row) !== menu) continue
                            viewMenu.takeMenu(row)
                            break
                        }
                    }
                }
                MenuSeparator { objectName: "viewPanelMenuSeparator" }
                ThemedMenuItem {
                    objectName: "viewDrawingsMenuItem"
                    text: qsTr("Drawings")
                    showMark: true
                    marked: whiteboardOverlay.drawingListOpen
                    onTriggered: whiteboardOverlay.drawingListOpen = !whiteboardOverlay.drawingListOpen
                }

                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "hideAllPanelsMenuItem"
                    text: qsTr("Hide all panels")
                    shortcutText: "Tab"
                    showMark: true
                    marked: dockSpace.hideAll
                    onTriggered: dockSpace.hideAll = !dockSpace.hideAll
                }
                ThemedMenuItem {
                    objectName: "showViewerMenuItem"
                    text: qsTr("Show race view")
                    showMark: true
                    marked: Preferences.viewerVisible
                    enabled: !window.viewer.manualDriving
                    onTriggered: Preferences.viewerVisible = !Preferences.viewerVisible
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "fullScreenMenuItem"
                    text: qsTr("Full screen")
                    shortcutText: "F11"
                    showMark: true
                    marked: window.visibility === Window.FullScreen
                    onTriggered: window.toggleFullScreen()
                }
                ThemedMenuItem {
                    text: qsTr("Zoom in")
                    shortcutText: "Ctrl++"
                    enabled: AppTheme.userZoom < 1.6
                    onTriggered: window.setZoom(AppTheme.userZoom + 0.1)
                }
                ThemedMenuItem {
                    text: qsTr("Zoom out")
                    shortcutText: "Ctrl+-"
                    enabled: AppTheme.userZoom > 0.7
                    onTriggered: window.setZoom(AppTheme.userZoom - 0.1)
                }
                ThemedMenuItem {
                    text: qsTr("Reset zoom (%1%)").arg(Math.round(AppTheme.userZoom * 100))
                    shortcutText: "Ctrl+0"
                    onTriggered: window.setZoom(1.0)
                }
                MenuSeparator {}
                ThemedMenuItem {
                    objectName: "glassLookMenuItem"
                    text: qsTr("Glass look...")
                    onTriggered: glassLookPopup.open()
                }
                ThemedMenuItem {
                    objectName: "panelsLockedMenuItem"
                    text: qsTr("Keep panels in place")
                    showMark: true
                    marked: Preferences.panelsLocked
                    onTriggered: Preferences.panelsLocked = !Preferences.panelsLocked
                }
                ThemedMenuItem {
                    objectName: "panelGapsMenuItem"
                    text: qsTr("Space around panels")
                    showMark: true
                    marked: Preferences.panelGaps
                    onTriggered: Preferences.panelGaps = !Preferences.panelGaps
                }
                ThemedMenuItem {
                    objectName: "resetLayoutMenuItem"
                    text: qsTr("Reset layout")
                    onTriggered: dockSpace.resetLayout()
                }
            }

            GlassMenu {
                id: helpMenu
                objectName: "helpMenu"
                title: qsTr("&Help")
                onClosed: window.voiceGuideMenuOwned=false

                ThemedMenuItem {
                    objectName: "manualMenuItem"
                    text: qsTr("Manual")
                    onTriggered: Manual.open("setup")
                }

                ThemedMenuItem {
                    id: guideMenuItem
                    objectName: "guideMenuItem"
                    text: qsTr("Guided first run")
                    onTriggered: Guide.start()
                }

                ThemedMenuItem {
                    objectName: "checkForUpdatesMenuItem"
                    text: qsTr("Check for updates")
                    enabled: window.updater !== null
                    onTriggered: {
                        window.updater.checkNow()
                        updateDialog.open()
                    }
                }

                ThemedMenuItem {
                    objectName: "openLogFolderMenuItem"
                    text: qsTr("Open log folder")
                    enabled: window.logs !== null
                    onTriggered: window.logs.openFolder()
                }
            }
        }
    }

    // The menu bar as drawn, in the log (which menus a user's window shows).
    Timer {
        interval: 2000
        running: window.logs !== null
        onTriggered: {
            const menus = []
            for (let index = 0; index < menuBar.count; ++index) {
                const menu = menuBar.menuAt(index)
                const item = menuBar.itemAt(index)
                menus.push((menu ? menu.title : "?") + (item
                        ? " (" + (item.visible ? "shown" : "hidden") + ", x " + Math.round(item.x)
                          + ", width " + Math.round(item.width) + ")"
                        : " (no item)"))
            }
            window.logs.note("menu bar: " + menus.join(", ") + "; " + Math.round(menuBar.width)
                             + " wide, zoom " + AppTheme.userZoom + ", drawn at " + AppTheme.zoom.toFixed(3))
        }
    }

    // ---- File > Set packs folder (also offered when one is found) -------------
    GlassDialog {
        id: packsDialog
        objectName: "packsDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(560, parent.width - 32)
        title: qsTr("Packs directory")
        modal: true
        footer: Item {
            implicitHeight: 56
            ThemedButton {
                objectName: "closePacksDialogButton"
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Close")
                onClicked: packsDialog.close()
            }
        }
        // A file to open once the packs folder is set (Open map or replay).
        property string pendingFile: ""
        onClosed: window.loadMapIfReady()

    ColumnLayout {
        objectName: "packsDirectorySection"
        width: parent ? parent.width : implicitWidth
        spacing: 6

        Label {
            text: qsTr("Packs directory")
            font.weight: Font.Medium
        }

        Rectangle {
            objectName: "autoPacksSuggestion"
            Layout.fillWidth: true
            implicitHeight: autoPacksSuggestionLayout.implicitHeight
                            + 16
            radius: 8
            color: AppTheme.accentSoft
            border.width: 1
            border.color: AppTheme.accentBorder
            visible:
                Preferences.autoDetectedPacksDirectory.length
                > 0

            RowLayout {
                id: autoPacksSuggestionLayout
                anchors.fill: parent
                anchors.margins: 8
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        objectName: "autoPacksSuggestionText"
                        Layout.fillWidth: true
                        text: qsTr("This location was found automatically and should work. Apply?")
                        color: AppTheme.text
                        wrapMode: Text.WordWrap
                        font.pixelSize: 11
                        font.weight: Font.Medium
                    }

                    Label {
                        Layout.fillWidth: true
                        text: Preferences.autoDetectedPacksDirectory
                        color: AppTheme.textMuted
                        elide: Text.ElideMiddle
                        font.family: "monospace"
                        font.pixelSize: 9
                    }
                }

                ThemedButton {
                    objectName: "applyAutoPacksButton"
                    text: qsTr("Apply")
                    enabled: !window.controller.running
                             && !window.controller.extractingReplayInputs
                    onClicked:
                        Preferences.applyAutoDetectedPacksDirectory()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ThemedTextField {
                Layout.fillWidth: true
                text: Preferences.packsDirectory
                enabled: !window.controller.running
                         && !window.controller.extractingReplayInputs
                placeholderText: qsTr("Select installed Packs directory")
                selectByMouse: true
                onTextEdited:
                    Preferences.packsDirectory = text
            }

            ThemedButton {
                text: qsTr("Browse")
                enabled: !window.controller.running
                         && !window.controller.extractingReplayInputs
                onClicked:
                    Preferences.browseForPacksDirectory()
            }
        }

    }
    }

    Connections {
        target: Preferences
        function onAutoDetectedPacksDirectoryChanged() {
            if (Preferences.autoDetectedPacksDirectory.length > 0
                    && !packsDialog.visible)
                packsDialog.open()
        }
    }
}
