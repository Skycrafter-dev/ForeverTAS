import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "settings"

// TAS together (docs/REMOTE.md, "TAS together"): a session on one map with other
// people. Without one: your name, then start one on the shown tab's map, join
// one by its invite or from your groups, or rejoin the one you left. In one:
// the people, and for each their TASes with their live bests, where they are,
// and in a menu what can be done with them (branch a TAS into yours, use or
// copy its settings, go where they are, follow them, lend them your
// computer); and everyone's History rows.
Item {
    id: root

    // TogetherLink, the tabs, RemoteSearch (for your groups; null in tests that do not make one).
    required property var together
    required property var tabs
    property var remote: null
    readonly property var session: together ? together.session : null
    readonly property bool inSession: session !== null && session.status !== 0 && session.status !== 4
    readonly property var shownTas: tabs && tabs.current ? tabs.current.tas : null
    readonly property bool shownOnSessionMap: shownTas !== null && together.mapReady && shownTas.mapKey === together.mapKey
    readonly property var groups: remote === null ? [] : remote.groups.filter(group => !group.isPublic)
    // the group the session is shown to ("" invite only), by name
    readonly property string groupName: {
        const id = session ? session.group : ""
        if (id.length === 0) return ""
        const named = (remote === null ? [] : remote.groups).find(group => group.id === id)
        return named ? named.name : qsTr("a group")
    }
    // the name the others see: needed to start or join
    readonly property string yourName: session ? session.yourName : ""
    // the sessions your groups show: [{group, groupName, id, invite, name, map, people}]
    property var groupSessions: []
    // seconds since the epoch, ticking: attempts counted on between updates, "2 min ago"
    property double now: Date.now()
    // re-read when the people change (lending lines)
    property int peopleRevision: 0
    // Goes to where someone is (their TAS's time and their camera), in the race view.
    signal jumpTo(var position)
    // Ending the session for everyone was chosen (it can't be undone: the window asks first).
    signal endRequested()

    component Heading: Label {
        Layout.fillWidth: true
        Layout.topMargin: 4
        font.pixelSize: 13
        font.weight: Font.DemiBold
        color: AppTheme.text
    }
    component Note: Label {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        wrapMode: Text.WordWrap
        font.pixelSize: 12
        color: AppTheme.textMuted
    }
    // the actions on a row: smaller than the panel's own buttons
    component RowButton: ThemedButton {
        implicitHeight: 28
        leftPadding: 9
        rightPadding: 9
        font.pixelSize: 12
    }
    // a row's menu
    component MoreButton: ThemedIconButton {
        implicitWidth: 28
        implicitHeight: 26
        padding: 5
        icon.source: "qrc:/icons/ellipsis.svg"
        ToolTip.visible: hovered
        ToolTip.delay: 600
    }
    component Dot: Rectangle {
        property bool on: false
        property color onColor: AppTheme.success
        implicitWidth: 8
        implicitHeight: 8
        radius: 4
        color: on ? onColor : Qt.rgba(1, 1, 1, 0.22)
    }

    function count(value) {
        if (value >= 1e9) return (value / 1e9).toFixed(1) + "G"
        if (value >= 1e6) return (value / 1e6).toFixed(1) + "M"
        if (value >= 1e3) return (value / 1e3).toFixed(1) + "k"
        return String(Math.round(value))
    }
    // (someone away: as last heard, not counted on)
    function attemptsNow(row) {
        const extra = row.searching && !row.away ? row.attemptsPerSecond * Math.max(0, now - row.attemptsAt) / 1000 : 0
        return row.attempts + extra
    }
    function ago(ms) {
        const seconds = Math.max(0, Math.round((now - ms) / 1000))
        if (seconds < 60) return qsTr("just now")
        if (seconds < 3600) return qsTr("%1 min ago").arg(Math.floor(seconds / 60))
        return qsTr("%1 h ago").arg(Math.floor(seconds / 3600))
    }
    function raceTime(ms) {
        const total = Math.max(0, ms) / 1000
        const minutes = Math.floor(total / 60)
        const rest = (total - minutes * 60).toFixed(2)
        return minutes > 0 ? minutes + ":" + (rest < 10 ? "0" : "") + rest : rest
    }
    function statusText() {
        if (!session) return ""
        switch (session.status) {
        case 1: return qsTr("Connecting...")
        case 3: return qsTr("Connection lost: connecting again...")
        default: return ""
        }
    }
    // a TAS's second line: its best, its search
    function tasLine(row) {
        const best = row.result.length > 0 ? row.result : row.hasRun ? qsTr("Base run") : qsTr("No run yet")
        if (row.away)
            return row.attempts > 0 ? qsTr("%1 · %2 attempts when last heard").arg(best).arg(count(row.attempts)) : best
        if (row.searching)
            return qsTr("%1 · searching: %2 attempts, %3/s").arg(best).arg(count(attemptsNow(row))).arg(count(row.attemptsPerSecond))
        return row.attempts > 0 ? qsTr("%1 · %2 attempts").arg(best).arg(count(row.attempts)) : best
    }
    // what lending is doing, in a line per person (both ways)
    function lendingLines() {
        void peopleRevision
        const lines = []
        const people = session ? session.people : null
        if (!people) return lines
        for (let i = 0; i < people.count; ++i) {
            const p = people.get(i)
            if (p.isYou) continue
            if (p.lendingToThem) {
                let text = ""
                switch (p.lendState) {
                case "waiting": text = qsTr("Lending to %1: waiting for %1's window to open a room for your computer...").arg(p.name); break
                case "connecting": text = qsTr("Lending to %1: your computer is joining %1's room...").arg(p.name); break
                case "connected":
                    text = p.myMachinesUsed ? qsTr("Lent to %1: connected, and %1's running search uses it.").arg(p.name)
                                            : qsTr("Lent to %1: connected. %1's searches use it from their next start; one already running keeps the machines it started with.").arg(p.name)
                    break
                case "paused": text = qsTr("Lending to %1 waits: %2.").arg(p.name).arg(p.lendPause); break
                case "away": text = qsTr("Lending to %1: %1 is away; it carries on when %1 is back.").arg(p.name); break
                }
                lines.push({ text: text, ok: p.lendState === "connected", person: p.id })
            }
            if (p.lendingToYou) {
                const machines = p.theirMachines
                const text = machines === 0
                        ? qsTr("%1 lends you their computer: it is joining your room...").arg(p.name)
                        : p.theirMachinesUsed
                        ? (machines === 1 ? qsTr("%1 lends you their computer: 1 machine connected, your running search uses it.").arg(p.name)
                                          : qsTr("%1 lends you their computer: %2 machines connected, your running search uses them.").arg(p.name).arg(machines))
                        : (machines === 1 ? qsTr("%1 lends you their computer: 1 machine connected. Your searches on this map use it from their next start: stop and start a running one to use it now.").arg(p.name)
                                          : qsTr("%1 lends you their computer: %2 machines connected. Your searches on this map use them from their next start: stop and start a running one to use them now.").arg(p.name).arg(machines))
                lines.push({ text: text, ok: machines > 0, person: p.id })
            }
        }
        return lines
    }
    function refreshGroupSessions() {
        groupSessions = []
        for (const group of groups)
            session.listGroupSessions(group.id)
    }

    Timer {
        interval: 1000
        repeat: true
        running: root.visible && root.inSession
        onTriggered: root.now = Date.now()
    }
    Connections {
        target: root.session
        function onGroupSessionsListed(group, sessions, error) {
            const named = root.groups.find(g => g.id === group)
            const list = root.groupSessions.filter(s => s.group !== group)
            for (const s of sessions)
                list.push(Object.assign({ group: group, groupName: named ? named.name : "" }, s))
            root.groupSessions = list
        }
    }
    Connections {
        target: root.session ? root.session.people : null
        function onDataChanged() { root.peopleRevision++ }
        function onCountChanged() { root.peopleRevision++ }
    }
    // A lazily opened panel can already be visible when constructed; there
    // need not be a false -> true notification. Coalesce both signals to
    // one refresh and recheck visibility if it closed in the meantime.
    function refreshVisibleGroups() {
        if (visible && !inSession) refreshGroupSessions()
    }
    onVisibleChanged: if (visible) Qt.callLater(root.refreshVisibleGroups)
    Component.onCompleted: if (visible) Qt.callLater(root.refreshVisibleGroups)

    LiveTasCard {
        id: card
        together: root.together
    }

    // ---- menus (for the row they were opened on) ----
    GlassMenu {
        id: sessionMenu
        objectName: "togetherSessionMenu"
        ThemedMenuItem {
            text: qsTr("Copy invite")
            onTriggered: root.together.copyInvite()
        }
        ThemedMenuItem {
            text: qsTr("Change your name...")
            onTriggered: root.renaming = true
        }
        MenuSeparator {}
        ThemedMenuItem {
            objectName: "togetherLeave"
            text: qsTr("Leave (you can rejoin while it goes on)")
            onTriggered: root.together.leave()
        }
        ThemedMenuItem {
            objectName: "togetherClose"
            visible: root.session !== null && root.session.host
            height: visible ? implicitHeight : 0
            text: qsTr("End for everyone...")
            onTriggered: root.endRequested()
        }
    }
    GlassMenu {
        id: personMenu
        objectName: "togetherPersonMenu"
        property var person: ({})
        readonly property bool canGo: (person.positionTas ?? "") !== "" && !person.away && root.shownOnSessionMap
        ThemedMenuItem {
            objectName: "personGoThere"
            text: qsTr("Go where %1 is").arg(personMenu.person.name ?? "")
            enabled: personMenu.canGo
            onTriggered: root.jumpTo(root.together.positionOf(personMenu.person.id))
        }
        ThemedMenuItem {
            objectName: "personFollow"
            text: root.together.following === personMenu.person.id ? qsTr("Stop following %1").arg(personMenu.person.name ?? "")
                                                                    : qsTr("Follow %1").arg(personMenu.person.name ?? "")
            enabled: root.together.following === personMenu.person.id || personMenu.canGo
            onTriggered: root.together.following = root.together.following === personMenu.person.id ? "" : personMenu.person.id
        }
        MenuSeparator {}
        ThemedMenuItem {
            objectName: "personLend"
            text: qsTr("Lend my computer to %1").arg(personMenu.person.name ?? "")
            showMark: true
            marked: personMenu.person.lendingToThem === true
            onTriggered: root.session.lendTo(personMenu.person.id, !(personMenu.person.lendingToThem === true))
        }
    }
    GlassMenu {
        id: tasMenu
        objectName: "togetherTasMenu"
        property var row: ({})
        ThemedMenuItem {
            objectName: "tasBranch"
            text: qsTr("Copy their best into a TAS of yours...")
            enabled: tasMenu.row.hasRun === true && root.together.mapReady
            onTriggered: root.together.branchBest(tasMenu.row.person, tasMenu.row.id)
        }
        ThemedMenuItem {
            objectName: "tasUseSettings"
            text: qsTr("Use these settings in this tab...")
            enabled: (tasMenu.row.settingsCode ?? "").length > 0
            onTriggered: root.together.useSettings(tasMenu.row.person, tasMenu.row.id)
        }
        ThemedMenuItem {
            objectName: "tasCopySettings"
            text: qsTr("Copy settings code")
            enabled: (tasMenu.row.settingsCode ?? "").length > 0
            onTriggered: root.together.copySettings(tasMenu.row.person, tasMenu.row.id)
        }
    }


    // your name, changed from the session's menu
    property bool renaming: false

    ScrollView {
        id: scroll
        objectName: "liveTasScroll"
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth

        ColumnLayout {
            width: scroll.availableWidth
            spacing: 8

            Item { implicitHeight: 2 }

            // ---- your name: what the others see ----
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: !root.inSession || root.renaming
                spacing: 4
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Label {
                        text: qsTr("Your name")
                        color: AppTheme.text
                        font.weight: Font.Medium
                    }
                    ThemedTextField {
                        id: nameField
                        objectName: "togetherYourName"
                        Layout.fillWidth: true
                        placeholderText: qsTr("The name the others see")
                        selectByMouse: true
                        maximumLength: 40
                        text: root.yourName
                        onEditingFinished: if (text.trim().length > 0 && root.session) root.session.setYourName(text)
                        onAccepted: root.renaming = false
                    }
                    RowButton {
                        visible: root.renaming
                        text: qsTr("Done")
                        onClicked: {
                            if (nameField.text.trim().length > 0) root.session.setYourName(nameField.text)
                            root.renaming = false
                        }
                    }
                }
                Note {
                    text: root.yourName.length > 0 || nameField.text.trim().length > 0
                          ? qsTr("The others see you by this name.")
                          : qsTr("Type the name the others will see first: starting and joining need one.")
                    color: root.yourName.length > 0 || nameField.text.trim().length > 0 ? AppTheme.textMuted : AppTheme.warning
                }
            }

            // ---- no session: start or join one ----
            ColumnLayout {
                id: startColumn
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: !root.inSession
                spacing: 8
                readonly property bool named: nameField.text.trim().length > 0
                function useName() {
                    if (root.session && nameField.text.trim() !== root.yourName) root.session.setYourName(nameField.text)
                }

                // the session left, while it may still go on
                Rectangle {
                    objectName: "togetherRejoinCard"
                    Layout.fillWidth: true
                    visible: (root.together.lastSession.invite ?? "").length > 0
                    implicitHeight: rejoinRow.implicitHeight + 16
                    radius: 8
                    color: AppTheme.surfaceAlternate
                    border.width: 1
                    border.color: AppTheme.border
                    RowLayout {
                        id: rejoinRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8
                        Note {
                            text: qsTr("You left %1 (%2). It goes on while someone is in it.")
                                  .arg(root.together.lastSession.name ?? "").arg(root.together.lastSession.mapName ?? "")
                        }
                        ThemedButton {
                            objectName: "togetherRejoin"
                            text: qsTr("Rejoin")
                            highlighted: true
                            enabled: startColumn.named && root.together.busy.length === 0
                            onClicked: {
                                startColumn.useName()
                                root.together.join(root.together.lastSession.invite)
                            }
                        }
                    }
                }

                Note {
                    text: qsTr("TAS a map together, live: everyone sees everyone's TASes, bests, settings and History, and can branch them into TASes of their own. Nobody changes someone else's TAS.")
                }

                Heading { text: qsTr("Start a session") }
                Note {
                    text: root.shownTas && root.shownTas.stored
                          ? qsTr("On this tab's map: %1").arg(root.shownTas.mapName)
                          : qsTr("Open a map in this tab first: the session is on its map.")
                }
                ThemedTextField {
                    id: sessionName
                    objectName: "togetherSessionName"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Session name (optional)")
                    selectByMouse: true
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    StyledComboBox {
                        id: showTo
                        objectName: "togetherShowTo"
                        visible: root.groups.length > 0
                        Layout.fillWidth: true
                        textRole: "text"
                        valueRole: "value"
                        model: [{ text: qsTr("Invite only"), value: "" }]
                               .concat(root.groups.map(group => ({ text: qsTr("Show to %1").arg(group.name), value: group.id })))
                    }
                    Item { Layout.fillWidth: true; visible: !showTo.visible }
                    ThemedButton {
                        objectName: "togetherStart"
                        text: qsTr("Start")
                        highlighted: true
                        enabled: startColumn.named && root.shownTas !== null && root.shownTas.stored
                                 && root.together.busy.length === 0
                        onClicked: {
                            startColumn.useName()
                            root.together.start(sessionName.text, showTo.visible ? (showTo.currentValue ?? "") : "")
                        }
                    }
                }

                Heading { text: qsTr("Join a session") }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    ThemedTextField {
                        id: inviteField
                        objectName: "togetherInvite"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Paste an invite")
                        selectByMouse: true
                        font.family: "monospace"
                        onAccepted: if (joinButton.enabled) joinButton.clicked()
                    }
                    ThemedButton {
                        id: joinButton
                        objectName: "togetherJoin"
                        text: qsTr("Join")
                        enabled: startColumn.named && inviteField.text.trim().length > 0 && root.together.busy.length === 0
                        onClicked: {
                            startColumn.useName()
                            root.together.join(inviteField.text.trim())
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.groups.length > 0
                    Heading { text: qsTr("Your groups' sessions") }
                    ThemedButton {
                        objectName: "togetherRefreshGroups"
                        text: qsTr("Refresh")
                        onClicked: root.refreshGroupSessions()
                    }
                }
                Note {
                    visible: root.groups.length === 0
                    text: qsTr("Sessions started for a ForeverTAS@home group you are in show here (Edit > Preferences > Remote).")
                }
                Note {
                    visible: root.groups.length > 0 && root.groupSessions.length === 0
                    text: qsTr("None right now.")
                }
                Repeater {
                    model: root.groupSessions
                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: groupRow.implicitHeight + 16
                        radius: 8
                        color: AppTheme.surfaceAlternate
                        border.width: 1
                        border.color: AppTheme.border
                        RowLayout {
                            id: groupRow
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 8
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: modelData.name
                                    color: AppTheme.text
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: [modelData.map.name, modelData.groupName,
                                           (modelData.people ?? []).map(p => p.name + (p.away ? qsTr(" (away)") : "")).join(", ")]
                                          .filter(part => part.length > 0).join("  ·  ")
                                    color: AppTheme.textMuted
                                    font.pixelSize: 12
                                    wrapMode: Text.WordWrap
                                }
                            }
                            ThemedButton {
                                text: qsTr("Join")
                                enabled: startColumn.named && root.together.busy.length === 0
                                onClicked: {
                                    startColumn.useName()
                                    root.together.join(modelData.invite)
                                }
                            }
                        }
                    }
                }
            }

            // ---- what it is doing, what went wrong ----
            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: root.together.busy.length > 0
                spacing: 8
                BusyIndicator {
                    implicitWidth: 18
                    implicitHeight: 18
                    running: parent.visible
                }
                Note {
                    objectName: "togetherBusy"
                    text: root.together.busy
                }
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: problemText.text.length > 0 && root.together.busy.length === 0
                implicitHeight: problemText.implicitHeight + 14
                radius: 7
                color: AppTheme.errorSoft
                Label {
                    id: problemText
                    objectName: "togetherProblem"
                    anchors.fill: parent
                    anchors.margins: 7
                    wrapMode: Text.WordWrap
                    font.pixelSize: 12
                    color: AppTheme.text
                    textFormat: Text.PlainText
                    text: root.together.problem
                }
            }

            // ---- a large map: built when asked ----
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: root.together.mapQuestion.length > 0
                spacing: 6
                Note {
                    objectName: "togetherMapQuestion"
                    text: root.together.mapQuestion
                }
                ThemedButton {
                    objectName: "togetherBuildMap"
                    text: qsTr("Build the map")
                    highlighted: true
                    onClicked: root.together.buildMap()
                }
            }

            // ---- in a session ----
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                visible: root.inSession
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Dot {
                        on: root.session && root.session.status === 2
                        color: root.session && root.session.status === 3 ? AppTheme.warning
                               : on ? AppTheme.success : Qt.rgba(1, 1, 1, 0.22)
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 1
                        Label {
                            objectName: "togetherSessionTitle"
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: root.session ? root.session.name : ""
                            color: AppTheme.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        Label {
                            objectName: "togetherSessionWhere"
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: root.session ? [root.session.mapName,
                                                  root.groupName.length > 0 ? qsTr("shown to %1").arg(root.groupName)
                                                                            : qsTr("invite only")].join("  ·  ") : ""
                            color: AppTheme.textMuted
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }
                    }
                    MoreButton {
                        objectName: "togetherSessionMenuButton"
                        ToolTip.text: qsTr("Invite, your name, leave")
                        onClicked: sessionMenu.popup(this, 0, height)
                    }
                }
                // the connection when it is not there: in full
                Label {
                    objectName: "togetherStatus"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: root.statusText()
                    color: root.session && root.session.status === 3 ? AppTheme.warning : AppTheme.textMuted
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    ThemedTextField {
                        objectName: "togetherInviteShown"
                        Layout.fillWidth: true
                        readOnly: true
                        selectByMouse: true
                        font.family: "monospace"
                        text: root.session ? root.session.invite : ""
                    }
                    ThemedButton {
                        objectName: "togetherCopyInvite"
                        text: qsTr("Copy invite")
                        onClicked: root.together.copyInvite()
                    }
                }
                // lending, both ways: what it is doing now
                Rectangle {
                    id: lendingBanner
                    objectName: "togetherLending"
                    Layout.fillWidth: true
                    readonly property var lines: root.lendingLines()
                    visible: lines.length > 0
                    implicitHeight: lendingColumn.implicitHeight + 14
                    radius: 7
                    color: AppTheme.accentSoft
                    border.width: 1
                    border.color: AppTheme.accentBorder
                    ColumnLayout {
                        id: lendingColumn
                        anchors.fill: parent
                        anchors.margins: 7
                        spacing: 4
                        Repeater {
                            model: lendingBanner.lines
                            delegate: RowLayout {
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 7
                                Dot {
                                    Layout.alignment: Qt.AlignTop
                                    Layout.topMargin: 4
                                    on: modelData.ok
                                    onColor: AppTheme.success
                                }
                                Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: modelData.text
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: 12
                                    color: AppTheme.text
                                }
                            }
                        }
                    }
                }
                Note {
                    visible: root.together.mapReady && !root.shownOnSessionMap
                    text: qsTr("The shown tab is not on the session's map: others see your TASes on it, not where you are.")
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: root.together.mapReady && !root.shownOnSessionMap
                    ThemedButton {
                        text: qsTr("Open the session's map")
                        onClicked: root.together.openMap()
                    }
                }

                // ---- the people ----
                Heading { text: qsTr("People") }
                Repeater {
                    model: root.session ? root.session.people : null
                    delegate: Rectangle {
                        id: personCard
                        required property var model
                        required property string id
                        required property string name
                        required property bool isYou
                        required property bool isHost
                        required property bool away
                        required property bool lendingToThem
                        required property bool lendingToYou
                        required property int tases
                        required property var positionTas
                        required property var positionTasName
                        required property var positionTime
                        readonly property bool followed: root.together.following === id
                        objectName: "person_" + name
                        Layout.fillWidth: true
                        implicitHeight: personColumn.implicitHeight + 16
                        radius: 8
                        color: AppTheme.surfaceAlternate
                        border.width: 1
                        border.color: followed || lendingToThem ? AppTheme.accentBorder : AppTheme.border

                        ColumnLayout {
                            id: personColumn
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 4

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Dot { on: !personCard.away; onColor: AppTheme.success }
                                Label {
                                    textFormat: Text.PlainText
                                    text: personCard.isYou ? (personCard.name.length > 0 ? qsTr("%1 (you)").arg(personCard.name) : qsTr("You"))
                                                           : personCard.name
                                    color: personCard.away ? AppTheme.textMuted : AppTheme.text
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                    Layout.maximumWidth: 170
                                }
                                Label {
                                    objectName: "personTags_" + personCard.name
                                    Layout.fillWidth: true
                                    text: [personCard.isHost ? qsTr("started it") : "",
                                           personCard.away ? qsTr("away") : "",
                                           personCard.followed ? qsTr("followed") : "",
                                           personCard.lendingToThem ? qsTr("you lend to them") : "",
                                           personCard.lendingToYou ? qsTr("lends to you") : ""]
                                          .filter(p => p.length > 0).join("  ·  ")
                                    color: personCard.away ? AppTheme.warning
                                           : personCard.lendingToYou || personCard.followed ? AppTheme.accent : AppTheme.textMuted
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                                MoreButton {
                                    objectName: "personMenu_" + personCard.name
                                    visible: !personCard.isYou
                                    ToolTip.text: qsTr("Go there, follow, lend your computer")
                                    onClicked: {
                                        personMenu.person = root.session.people.get(personCard.model.index)
                                        personMenu.popup(this, 0, height)
                                    }
                                }
                            }
                            // where they are (as last heard, when away)
                            Label {
                                objectName: "personWhere_" + personCard.name
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                                visible: !personCard.isYou
                                text: {
                                    const where = personCard.positionTas !== undefined && personCard.positionTas !== ""
                                                  ? qsTr("On %1 at %2").arg(personCard.positionTasName || qsTr("a TAS"))
                                                                       .arg(root.raceTime(personCard.positionTime))
                                                  : qsTr("Not on this map's timeline")
                                    return personCard.away ? qsTr("Away: connection lost. Last seen: %1").arg(where.charAt(0).toLowerCase() + where.slice(1))
                                                           : where
                                }
                                color: AppTheme.textMuted
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                            }
                            Note {
                                visible: personCard.isYou
                                text: root.together.sharedCount === 1 ? qsTr("You share 1 TAS.")
                                                                      : qsTr("You share %1 TASes.").arg(root.together.sharedCount)
                            }
                            // their TASes
                            Repeater {
                                model: root.session ? root.session.tases : null
                                delegate: Rectangle {
                                    id: tasRow
                                    required property var model
                                    readonly property bool mine: model.person === personCard.id
                                    objectName: "tas_" + personCard.name + "_" + model.name
                                    visible: mine
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: mine ? implicitHeight : 0
                                    implicitHeight: tasLine.implicitHeight + 8
                                    radius: 6
                                    color: tasHover.hovered ? AppTheme.surface : "transparent"
                                    HoverHandler {
                                        id: tasHover
                                        onHoveredChanged: {
                                            if (hovered) card.show(tasRow, tasRow.model)
                                            else card.leave(tasRow)
                                        }
                                    }
                                    RowLayout {
                                        id: tasLine
                                        anchors.fill: parent
                                        anchors.margins: 4
                                        spacing: 8
                                        Dot {
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 5
                                            on: tasRow.model.searching && !tasRow.model.away
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 0
                                            Label {
                                                Layout.fillWidth: true
                                                textFormat: Text.PlainText
                                                text: tasRow.model.name
                                                color: AppTheme.text
                                                elide: Text.ElideRight
                                            }
                                            Label {
                                                objectName: "tasBest_" + personCard.name + "_" + tasRow.model.name
                                                textFormat: Text.PlainText
                                                Layout.fillWidth: true
                                                text: root.tasLine(tasRow.model)
                                                color: tasRow.model.searching && !tasRow.model.away ? AppTheme.success : AppTheme.textMuted
                                                font.pixelSize: 12
                                                wrapMode: Text.WordWrap
                                            }
                                        }
                                        MoreButton {
                                            objectName: "tasMenu_" + personCard.name + "_" + tasRow.model.name
                                            Layout.alignment: Qt.AlignTop
                                            ToolTip.text: qsTr("Branch it, use or copy its settings")
                                            onClicked: {
                                                tasMenu.row = root.session.tases.get(tasRow.model.index)
                                                tasMenu.popup(this, 0, height)
                                            }
                                        }
                                    }
                                }
                            }
                            Note {
                                visible: !personCard.isYou && personCard.tases === 0
                                text: qsTr("No TAS on this map yet.")
                            }
                        }
                    }
                }

                // ---- everyone's History ----
                Heading {
                    text: qsTr("History")
                    visible: root.session && root.session.history.count > 0
                }
                Repeater {
                    model: root.session ? root.session.history : null
                    delegate: Rectangle {
                        id: historyRow
                        required property var model
                        required property int index
                        objectName: "history_" + index
                        visible: index < 60
                        Layout.fillWidth: true
                        Layout.preferredHeight: visible ? implicitHeight : 0
                        implicitHeight: historyLine.implicitHeight + 8
                        radius: 6
                        color: index % 2 === 0 ? AppTheme.panelAlternate : "transparent"
                        RowLayout {
                            id: historyLine
                            anchors.fill: parent
                            anchors.margins: 4
                            spacing: 8
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Label {
                                        textFormat: Text.PlainText
                                        text: historyRow.model.result.length > 0 ? historyRow.model.result : qsTr("No result")
                                        color: AppTheme.text
                                        font.pixelSize: 12
                                    }
                                    Label {
                                        visible: historyRow.model.gain.length > 0
                                        text: historyRow.model.gain
                                        color: AppTheme.accent
                                        font.pixelSize: 12
                                    }
                                    Item { Layout.fillWidth: true }
                                    Label {
                                        text: root.ago(historyRow.model.at)
                                        color: AppTheme.textFaint
                                        font.pixelSize: 11
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: [historyRow.model.personName,
                                           historyRow.model.tasName.length > 0 ? qsTr("TAS %1").arg(historyRow.model.tasName) : "",
                                           historyRow.model.source,
                                           historyRow.model.baseRevision >= 0 ? qsTr("base r%1").arg(historyRow.model.baseRevision) : ""]
                                          .filter(p => p && p.length > 0).join("  ·  ")
                                    color: AppTheme.textMuted
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }
                            }
                            RowButton {
                                objectName: "branchRow_" + historyRow.index
                                text: qsTr("Branch")
                                enabled: root.together.mapReady && historyRow.model.rowId.length > 0
                                onClicked: root.together.branchHistory(historyRow.model.person, historyRow.model.rowId)
                                ToolTip.visible: hovered
                                ToolTip.delay: 600
                                ToolTip.text: qsTr("A TAS of yours from this row's inputs")
                            }
                        }
                    }
                }
            }
            Item { implicitHeight: 8 }
        }
    }
}
