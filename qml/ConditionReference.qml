import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// Property browser for condition and custom-target editors; its header folds
// it to one row (remembered for every editor).
// Names are browsed as a tree: the search text "car.prev.sp" opens the
// "car" branch, then "prev", and lists its children that contain "sp".
// While the editor has focus, the search follows the word at the caret.
ColumnLayout {
    id: root
    property var controller
    property var editor
    property bool customTarget: false
    property bool telemetry: false
    // the list's height at most (it scrolls past it)
    property real listHeight: 240
    // The tree and its search (C++): rows for the branch open.
    ConditionBrowser {
        id: browser
        reference: root.controller ? root.controller.conditionReference : []
        customTarget: root.customTarget
        telemetry: root.telemetry
        pointTarget: !!root.controller && root.controller.evaluationTargetId === "point-target"
        query: filter.text
    }
    readonly property var entries: browser.entries
    readonly property var rows: browser.rows
    readonly property var crumbs: browser.crumbs
    readonly property bool found: browser.found
    readonly property string currentPath: browser.currentPath
    Layout.fillWidth: true
    spacing: 6

    function openPath(path) {
        filter.text = path.length > 0 ? path + "." : ""
        list.currentIndex = 0
    }

    function tokenBeforeCursor() {
        return editor ? browser.wordBefore(editor.text, editor.cursorPosition) : ""
    }

    function followEditor() {
        if (!editor || !editor.activeFocus) return
        if (filter.text !== tokenBeforeCursor()) {
            filter.text = tokenBeforeCursor()
            list.currentIndex = 0
        }
    }

    // Ctrl+Space: search for the word at the caret and move focus to the
    // results so they can be picked with the keyboard.
    function complete() {
        if (!editor || !editor.enabled) return
        Preferences.conditionReferenceShown = true
        filter.text = tokenBeforeCursor()
        list.currentIndex = 0
        filter.forceActiveFocus()
    }

    // Replaces the word at the editor caret with the entry's canonical text.
    function insertEntry(entry) {
        if (!editor || !editor.enabled) return
        const word = browser.wordAround(editor.text, editor.cursorPosition)
        const start = word[0]
        editor.remove(start, word[1])
        editor.insert(start, entry.insertion)
        editor.cursorPosition = start + entry.insertion.length
        editor.forceActiveFocus()
        followEditor()
    }

    function activate(row) {
        if (!row) return
        if (row.entry) insertEntry(row.entry)
        else openPath(row.path)
    }

    Connections {
        target: root.editor
        function onCursorPositionChanged() { root.followEditor() }
        function onTextChanged() { root.followEditor() }
        function onActiveFocusChanged() { root.followEditor() }
    }

    ThemedItemDelegate {
        objectName: "conditionReferenceHeader"
        Layout.fillWidth: true
        leftPadding: 2
        rightPadding: 6
        topPadding: 4
        bottomPadding: 4
        Accessible.name: Preferences.conditionReferenceShown ? qsTr("Fold properties and functions")
                                                             : qsTr("Show properties and functions")
        ToolTip.visible: hovered
        ToolTip.delay: 600
        ToolTip.text: Preferences.conditionReferenceShown ? qsTr("Fold the list to this row")
                                                          : qsTr("Show the list")
        onClicked: Preferences.conditionReferenceShown = !Preferences.conditionReferenceShown
        background: Rectangle {
            radius: 6
            color: parent.hovered ? AppTheme.selection : "transparent"
        }
        contentItem: RowLayout {
            spacing: 6
            IconImage {
                source: Preferences.conditionReferenceShown ? "qrc:/icons/chevron-down.svg"
                                                            : "qrc:/icons/chevron-right.svg"
                sourceSize: Qt.size(14, 14)
                color: AppTheme.textMuted
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Properties and functions")
                font.weight: Font.Medium
                wrapMode: Text.WordWrap
            }
        }
    }

    ThemedTextField {
        id: filter
        objectName: "conditionReferenceFilter"
        visible: Preferences.conditionReferenceShown
        Layout.fillWidth: true
        placeholderText: qsTr("Search, e.g. car.speed")
        selectByMouse: true
        color: AppTheme.text
        placeholderTextColor: AppTheme.textFaint
        selectionColor: AppTheme.selection
        selectedTextColor: AppTheme.text
        Accessible.name: qsTr("Search properties and functions")
        onTextEdited: list.currentIndex = 0
        onAccepted: root.activate(root.rows[list.currentIndex] ?? root.rows[0])
        Keys.onDownPressed: list.currentIndex = Math.min(list.currentIndex + 1, list.count - 1)
        Keys.onUpPressed: list.currentIndex = Math.max(list.currentIndex - 1, 0)
        Keys.onEscapePressed: if (root.editor) root.editor.forceActiveFocus()
        background: Rectangle {
            color: AppTheme.surface
            border.width: 1
            border.color: filter.activeFocus ? AppTheme.focus : AppTheme.border
            radius: 6
        }
    }

    Flow {
        objectName: "conditionReferencePath"
        visible: Preferences.conditionReferenceShown
        Layout.fillWidth: true
        // hidden, it keeps its place: what is around never moves as the
        // caret (or a selection being dragged) moves
        readonly property bool shown: browser.found && root.currentPath.length > 0
        opacity: shown ? 1 : 0
        enabled: shown
        spacing: 2

        ThemedButton {
            objectName: "conditionReferenceAllButton"
            flat: true
            text: qsTr("All")
            implicitHeight: 26
            topPadding: 2
            bottomPadding: 2
            onClicked: root.openPath("")
        }
        Repeater {
            model: browser.crumbs
            delegate: Row {
                required property var modelData
                spacing: 2
                Label {
                    height: 26
                    verticalAlignment: Text.AlignVCenter
                    text: "›"
                    color: AppTheme.textMuted
                }
                ThemedButton {
                    flat: true
                    text: modelData.label
                    font.family: "monospace"
                    implicitHeight: 26
                    topPadding: 2
                    bottomPadding: 2
                    onClicked: root.openPath(modelData.path)
                }
            }
        }
    }

    // The results: always listHeight tall, whatever they hold.
    Item {
        visible: Preferences.conditionReferenceShown
        Layout.fillWidth: true
        Layout.preferredHeight: root.listHeight

        Label {
            objectName: "conditionReferenceEmpty"
            width: parent.width
            visible: root.rows.length === 0
            text: !browser.found
                  ? qsTr("Nothing is named “%1”.").arg(browser.unknownPath)
                  : qsTr("No matches.")
            color: AppTheme.textMuted
            wrapMode: Text.WordWrap
            font.pixelSize: 12
        }

        ListView {
            id: list
            objectName: "conditionReferenceList"
            visible: count > 0
            anchors.fill: parent
            clip: true
            model: root.rows
            spacing: 1
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            delegate: ThemedItemDelegate {
                id: row
                required property var modelData
                required property int index
                width: ListView.view.width
                highlighted: ListView.isCurrentItem && filter.activeFocus
                // Branches stay browsable while the editor is read-only.
                enabled: modelData.branch || (root.editor && root.editor.enabled)
                topPadding: 4
                bottomPadding: 4
                rightPadding: modelData.branch ? 36 : 8
                Accessible.name: modelData.entry ? qsTr("Insert %1").arg(modelData.entry.name)
                                                 : qsTr("Open %1").arg(modelData.path)
                contentItem: Column {
                    spacing: 1
                    RowLayout {
                        width: parent.width
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: row.modelData.label
                            font.family: "monospace"
                            color: row.effectiveTextColor
                            elide: Text.ElideRight
                        }
                        Label {
                            text: row.modelData.entry
                                  ? row.modelData.entry.type + " · " + row.modelData.entry.units
                                  : row.modelData.entryCount === 1 ? qsTr("1 property")
                                  : qsTr("%1 properties").arg(row.modelData.entryCount)
                            color: AppTheme.textMuted
                            font.pixelSize: 11
                        }
                    }
                    Label {
                        width: parent.width
                        visible: text.length > 0
                        text: !row.modelData.entry
                              ? row.modelData.path === "last_improvement"
                                ? qsTr("last_improvement.<car field> reads the car at the last accepted score.")
                                : ""
                              : row.modelData.aliasOf.length > 0
                                ? qsTr("Short for %1. %2").arg(row.modelData.aliasOf).arg(row.modelData.entry.description)
                                : row.modelData.entry.description
                                  + (row.modelData.entry.aliases.length > 0
                                     ? " " + qsTr("Also written %1.").arg(row.modelData.entry.aliases.join(", "))
                                     : "")
                        color: AppTheme.textMuted
                        wrapMode: Text.WordWrap
                        font.pixelSize: 11
                    }
                }
                onClicked: root.activate(modelData)

                ThemedIconButton {
                    objectName: "conditionReferenceOpenButton"
                    visible: row.modelData.branch
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 26
                    implicitHeight: 26
                    padding: 5
                    icon.source: "qrc:/icons/chevron-right.svg"
                    icon.width: 16
                    icon.height: 16
                    Accessible.name: qsTr("Open %1").arg(row.modelData.path)
                    ToolTip.visible: hovered
                    ToolTip.delay: 350
                    ToolTip.text: qsTr("Show what is inside %1").arg(row.modelData.path)
                    onClicked: root.openPath(row.modelData.path)
                }
            }
        }
    }
}
