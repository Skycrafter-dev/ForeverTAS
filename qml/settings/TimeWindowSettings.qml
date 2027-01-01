import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// A time window as two bars over the run: the whole run (a click or drag
// moves the window, its length kept) and, under it, the window with some
// room each side, where its ends are dragged. Its times are typed above
// (each with a clock: the time shown); the ⋯ menu sets it to the full run,
// from now to the end, or until the search's end.
ColumnLayout {
    id: root

    // Only the draft is overlaid; the stored setting remains unchanged until commit.
    readonly property alias voiceMinimum: startField
    readonly property alias voiceMaximum: endField
    readonly property alias voiceEndMode: menuButton
    property bool voicePending: false
    readonly property string displayedTitle: voicePending ? qsTr("%1 · pending").arg(title) : title

    property var settings: ({})
    property var updateSetting
    property bool running: false
    property var viewer
    property string minimumKey: "minTimeMs"
    property string maximumKey: "maxTimeMs"
    property string title: qsTr("Time window")
    property string minimumLabel: qsTr("Window start")
    property string maximumLabel: qsTr("Window end")
    property color color: ThemeControls.AppTheme.accent
    // Window chains: which window this is ("pass:0", "target") and the
    // controller holding the chains; no chain button without them.
    property var chainController: null
    property string chainKey: ""
    // Its explanation in the Help panel: a pass's window, or the target's.
    property string helpId: "evaluation.window"
    // An end of 0 means the search's end (the scripted target's window).
    property bool zeroEndIsSearchEnd: false
    readonly property bool zeroEnd: zeroEndIsSearchEnd && Number(settings[maximumKey] ?? "0") === 0

    readonly property bool toSearchEnd: (settings.maxTimeMode ?? "fixed") === "horizon" || zeroEnd
    readonly property bool hasRun: !!viewer && viewer.loaded
    readonly property string nowMs: viewer ? String(viewer.currentTick * viewer.tickDurationMs) : ""
    readonly property string runEndMs: viewer
        ? String(Math.floor(viewer.durationMs / viewer.tickDurationMs) * viewer.tickDurationMs) : ""

    // the title above the times when both don't fit on one line
    readonly property bool narrow: width < rowTitle.implicitWidth + 2 * 104 + chainButton.implicitWidth
                                           + dash.implicitWidth + menuButton.Layout.preferredWidth + 5 * timesRow.spacing

    Layout.fillWidth: true
    spacing: 4

    Label {
        visible: root.narrow
        text: root.displayedTitle
        color: ThemeControls.AppTheme.textMuted
        font.pixelSize: 11
    }
    RowLayout {
        id: timesRow
        Layout.fillWidth: true
        spacing: 4

        Label {
            id: rowTitle
            visible: !root.narrow
            Layout.fillWidth: true
            Layout.minimumWidth: implicitWidth
            text: root.displayedTitle
            color: ThemeControls.AppTheme.textMuted
            font.pixelSize: 11
            elide: Text.ElideRight
        }
        WindowChainButton {
            id: chainButton
            controller: root.chainController
            chainKey: root.chainKey
            label: root.title
            running: root.running
        }
        WindowTimeField {
            id: startField
            nowValue: root.viewer ? root.nowMs : ""
            nowEnabled: root.hasRun
            fieldObjectName: "minimumTimeField"
            label: root.minimumLabel
            value: root.settings[root.minimumKey] ?? ""
            running: root.running
            onEdited: value => root.updateSetting(root.minimumKey, value)
        }
        Label {
            id: dash
            text: "–"
            color: ThemeControls.AppTheme.textFaint
        }
        WindowTimeField {
            id: endField
            nowValue: root.viewer ? root.nowMs : ""
            nowEnabled: root.hasRun
            fieldObjectName: "maximumTimeField"
            visible: !root.toSearchEnd
            label: root.maximumLabel
            value: root.settings[root.maximumKey] ?? ""
            running: root.running
            onEdited: value => root.updateSetting(root.maximumKey, value)
        }
        Label {
            visible: root.toSearchEnd
            text: qsTr("search end")
            color: ThemeControls.AppTheme.textMuted
            font.pixelSize: 11
        }
        Item {
            visible: root.narrow
            Layout.fillWidth: true
        }
        ThemeControls.ThemedIconButton {
            id: menuButton
            objectName: "timeWindowMenuButton"
            Layout.preferredWidth: 26
            Layout.preferredHeight: 24
            icon.source: "qrc:/icons/ellipsis.svg"
            icon.width: 14
            icon.height: 14
            enabled: !root.running
            Accessible.name: qsTr("Window choices")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: windowMenu.popup(menuButton, 0, menuButton.height)

            ThemeControls.GlassMenu {
                id: windowMenu

                ThemeControls.ThemedMenuItem {
                    objectName: "timeWindowFullRunButton"
                    text: qsTr("Full run")
                    enabled: root.hasRun
                    onTriggered: {
                        root.updateSetting("maxTimeMode", "fixed")
                        root.updateSetting(root.minimumKey, "0")
                        root.updateSetting(root.maximumKey, root.runEndMs)
                    }
                }
                ThemeControls.ThemedMenuItem {
                    objectName: "timeWindowPlayheadToEndButton"
                    text: qsTr("Now to end")
                    enabled: root.hasRun
                    onTriggered: {
                        root.updateSetting("maxTimeMode", "fixed")
                        root.updateSetting(root.minimumKey, root.nowMs)
                        root.updateSetting(root.maximumKey, root.runEndMs)
                    }
                }
                ThemeControls.ThemedMenuItem {
                    objectName: "timeWindowEndMode"
                    text: qsTr("Until the search's end")
                    showMark: true
                    marked: root.toSearchEnd
                    enabled: !root.zeroEnd || root.hasRun
                    onTriggered: {
                        // (read first: the end set below changes it)
                        const toFixed = root.toSearchEnd
                        // (an end of 0 that means it: the run's end instead)
                        if (root.zeroEnd)
                            root.updateSetting(root.maximumKey, root.runEndMs)
                        root.updateSetting("maxTimeMode", toFixed ? "fixed" : "horizon")
                    }
                }
            }
        }
    }

    WindowTrack {
        objectName: "timeWindowWholeRun"
        Layout.fillWidth: true
        Layout.preferredHeight: 12
        visible: root.hasRun
        enabled: !root.running
        viewer: root.viewer ?? null
        fromMs: Number(startField.parsedMs)
        toMs: Number(endField.parsedMs)
        toEnd: root.toSearchEnd
        color: root.color
        onEdited: (fromMs, toMs) => root.setWindow(fromMs, toMs)
    }

    WindowTrack {
        objectName: "timeWindowZoomed"
        Layout.fillWidth: true
        Layout.preferredHeight: Density.compact ? 32 : 40
        visible: root.hasRun
        enabled: !root.running
        zoomed: true
        viewer: root.viewer ?? null
        fromMs: Number(startField.parsedMs)
        toMs: Number(endField.parsedMs)
        toEnd: root.toSearchEnd
        color: root.color
        onEdited: (fromMs, toMs) => root.setWindow(fromMs, toMs)
    }

    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        text: startField.errorText || endField.errorText
        color: ThemeControls.AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }

    function setWindow(fromMs, toMs) {
        if (String(fromMs) !== String(root.settings[root.minimumKey] ?? ""))
            root.updateSetting(root.minimumKey, String(fromMs))
        if (!root.toSearchEnd && String(toMs) !== String(root.settings[root.maximumKey] ?? ""))
            root.updateSetting(root.maximumKey, String(toMs))
    }
}
