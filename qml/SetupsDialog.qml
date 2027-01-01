pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import "settings"
import ForeverTAS.Viewer 1.0

// Edit > Setups: yours and the built-in setups. A setup sets some parts of a
// tab (its passes, target, conditions...): each part has a page, ticked when
// the setup sets it; a tab the setup is used in keeps its other parts. Yours
// are edited here with the panels' own editors, working on the setup, not on
// the tab; each change is saved a moment later. Built-in ones don't change:
// a copy is made to edit, and they can be left out of the Setups menu. Not
// modal: while it is open the race view shows the setup's target (its shapes
// can be moved there), and the tab's own settings and Start wait until it
// closes. Nothing here changes size or moves as setups, pages or the preview
// change: the lists have a fixed width, the notes a fixed height.
GlassDialog {
    id: dialog

    // SetupLibrary
    required property var library
    required property var tabs
    property var viewer: null
    property var viewport: null
    // what the setup's search would try, on the tab's base run
    property string previewText: ""
    // the part page shown, and the setup shown when the window last closed
    property int pageIndex: 0
    property string lastShownId: ""
    readonly property var shown: library.shown
    // (the shown setup's row follows the chosen id a moment later)
    readonly property bool hasShown: library.editingId.length > 0 && shown.id === library.editingId
    readonly property var editor: library.editor
    readonly property bool editable: library.editable
    // (empty while no setup is shown)
    readonly property var included: shown.included ?? ({})
    readonly property var ticked: shown.ticked ?? ({})
    readonly property var pageData: library.partPages[pageIndex]
    readonly property bool pageIncluded: included[pageData.id] === true

    function choose(id) {
        if (id.length > 0)
            library.edit(id, tabs.currentIndex)
    }
    // a new setup shown, its name ready to be typed over
    function chooseNew(id) {
        if (id.length === 0) return   // refused: the setup shown stays
        choose(id)
        if (id.length > 0)
            Qt.callLater(() => {
                const field = editorBody.item?.nameEditor
                if (field) {
                    field.forceActiveFocus()
                    field.selectAll()
                }
            })
    }

    objectName: "setupsDialog"
    title: qsTr("Setups")
    modal: false
    dim: false
    closePolicy: Popup.CloseOnEscape
    // (Escape closes it from the start)
    focus: true
    leftPadding: 16
    rightPadding: 16
    bottomPadding: 12
    width: Math.min(980, parent ? parent.width - 32 : 980)
    height: Math.min(720, parent ? parent.height - 48 : 720)
    onAboutToShow: {
        editorBody.active = true
        x = Math.max(16, (parent.width - width) / 2)
        y = Math.max(16, (parent.height - height) / 2)
        if (!library.edit(lastShownId, tabs.currentIndex))
            choose(library.setups.length > 0 ? library.setups[0].id : "")
    }
    onAboutToHide: lastShownId = library.editingId
    onClosed: library.stopEditing()

    // the shown tab changes: the setup is edited on its map
    Connections {
        target: dialog.tabs
        function onCurrentChanged() {
            if (dialog.visible && dialog.hasShown)
                dialog.library.edit(dialog.library.editingId, dialog.tabs.currentIndex)
        }
    }

    // moved by its title
    header: Label {
        text: dialog.title
        elide: Label.ElideRight
        color: AppTheme.text
        font.bold: true
        leftPadding: 16
        rightPadding: 16
        topPadding: 14
        bottomPadding: 8
        DragHandler {
            property point start
            target: null
            cursorShape: Qt.SizeAllCursor
            onActiveChanged: if (active) start = Qt.point(dialog.x, dialog.y)
            onTranslationChanged: {
                if (!active)
                    return
                dialog.x = start.x + translation.x
                dialog.y = start.y + translation.y
            }
        }
    }

    // Close at the bottom right, as the other windows have it
    footer: Item {
        implicitHeight: closeRow.implicitHeight + 20
        RowLayout {
            id: closeRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 8
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            Item { Layout.fillWidth: true }
            ThemedButton {
                objectName: "closeSetupsButton"
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }
    }

    // a setup in the lists: its name and what it sets; built-in ones with a
    // lock, and an eye that keeps them in or out of the Setups menu
    component SetupRow: ThemedItemDelegate {
        id: row
        required property var modelData
        property string helpId: row.modelData.builtIn ? "setups.builtInRow" : "setups.ownRow"
        Layout.fillWidth: true
        highlighted: row.modelData.id === dialog.library.editingId
        leftPadding: 8
        rightPadding: 4
        topPadding: 5
        bottomPadding: 5
        onClicked: dialog.choose(row.modelData.id)

        contentItem: RowLayout {
            spacing: 8
            IconImage {
                visible: row.modelData.builtIn
                source: "qrc:/icons/lock.svg"
                sourceSize: Qt.size(13, 13)
                color: AppTheme.textFaint
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 2
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                opacity: row.modelData.hidden ? 0.5 : 1
                Label {
                    Layout.fillWidth: true
                    text: row.modelData.name
                    color: AppTheme.text
                    elide: Text.ElideRight
                }
                Label {
                    Layout.fillWidth: true
                    text: row.modelData.partsText
                    color: AppTheme.textFaint
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
            }
            ThemedIconButton {
                id: menuToggle
                objectName: "setupMenuToggle_" + row.modelData.id
                property string helpId: "setups.menuToggle"
                visible: row.modelData.builtIn
                implicitWidth: 26
                implicitHeight: 26
                padding: 5
                icon.source: row.modelData.hidden ? "qrc:/icons/eye-off.svg" : "qrc:/icons/eye.svg"
                icon.color: row.modelData.hidden ? AppTheme.textFaint : AppTheme.textMuted
                Accessible.name: row.modelData.hidden ? qsTr("Show in the Setups menu") : qsTr("Hide from the Setups menu")
                background: Rectangle {
                    radius: 4
                    color: menuToggle.hovered ? AppTheme.controlHover : "transparent"
                }
                onClicked: dialog.library.setHidden(row.modelData.id, !row.modelData.hidden)
            }
        }
    }

    // a list's heading
    component ListHeading: Label {
        color: AppTheme.textMuted
        font.pixelSize: 11
        font.bold: true
        leftPadding: 8
    }

    // The actual Popup is available from startup. Its private editing forms
    // are not the live tab's settings; construct them only on first open,
    // before about-to-show completes, then retain drafts and scroll state.
    contentItem: Loader {
        id: editorBody
        active: false
        sourceComponent: dialog.editorContent
    }
    readonly property Component editorContent: RowLayout {
        readonly property alias nameEditor: nameFieldHeight
        spacing: 0

        // the lists: yours, then every built-in one
        ColumnLayout {
            Layout.preferredWidth: 252
            Layout.minimumWidth: 252
            Layout.maximumWidth: 252
            Layout.fillHeight: true
            spacing: 8

            ScrollView {
                id: listScroll
                objectName: "setupListScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                // its scroll bar's room, kept: the rows never narrow
                rightPadding: 10
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                ColumnLayout {
                    width: listScroll.availableWidth
                    spacing: 2

                    ListHeading {
                        text: qsTr("YOURS")
                    }
                    Label {
                        objectName: "noOwnSetupsLabel"
                        visible: dialog.library.own.length === 0
                        Layout.fillWidth: true
                        leftPadding: 8
                        text: qsTr("None yet.")
                        color: AppTheme.textFaint
                        font.pixelSize: 12
                    }
                    Repeater {
                        model: dialog.library.own
                        delegate: SetupRow {
                            objectName: "setupRow_" + modelData.id
                        }
                    }
                    ListHeading {
                        Layout.topMargin: 12
                        text: qsTr("BUILT-IN")
                    }
                    Repeater {
                        model: dialog.library.builtIn
                        delegate: SetupRow {
                            objectName: "setupRow_" + modelData.id
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                ThemedButton {
                    objectName: "newSetupButton"
                    Layout.fillWidth: true
                    text: qsTr("New setup")
                    onClicked: dialog.chooseNew(dialog.library.createFromTab(dialog.tabs.currentIndex, qsTr("New setup")))
                }
                ThemedButton {
                    objectName: "pasteSetupButton"
                    Layout.fillWidth: true
                    text: qsTr("Paste code")
                    onClicked: dialog.chooseNew(dialog.library.pasteClipboard())
                }
            }
        }

        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 1
            Layout.leftMargin: 14
            Layout.rightMargin: 16
            color: AppTheme.border
        }

        // the setup shown
        ColumnLayout {
            Layout.fillWidth: true
            // its editors' own widths never widen it
            Layout.preferredWidth: 0
            Layout.fillHeight: true
            spacing: 10
            visible: dialog.hasShown

            FontMetrics {
                id: fontMetrics
            }

            // its name, Use in this tab, and more
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ThemedTextField {
                    id: nameFieldHeight
                    objectName: "setupNameField"
                    Layout.fillWidth: true
                    visible: dialog.editable
                    text: dialog.hasShown ? dialog.shown.name : ""
                    font.pixelSize: 15
                    onEditingFinished: dialog.library.setName(dialog.library.editingId, text)
                }
                Label {
                    objectName: "builtInSetupName"
                    Layout.fillWidth: true
                    Layout.preferredHeight: nameFieldHeight.implicitHeight
                    verticalAlignment: Text.AlignVCenter
                    visible: !dialog.editable
                    text: dialog.hasShown ? dialog.shown.name : ""
                    color: AppTheme.text
                    font.pixelSize: 15
                    font.bold: true
                    elide: Text.ElideRight
                }
                ThemedButton {
                    objectName: "useSetupButton"
                    text: qsTr("Use in this tab")
                    highlighted: true
                    onClicked: dialog.library.use(dialog.library.editingId, dialog.tabs.currentIndex)
                }
                ThemedIconButton {
                    id: moreButton
                    objectName: "setupMoreButton"
                    icon.source: "qrc:/icons/ellipsis.svg"
                    Accessible.name: qsTr("More")
                    onClicked: setupMenu.popup(moreButton, 0, moreButton.height)
                    GlassMenu {
                        id: setupMenu
                        ThemedMenuItem {
                            objectName: "copySetupCodeMenuItem"
                            text: qsTr("Copy settings code")
                            onTriggered: dialog.library.copyCode(dialog.library.editingId)
                        }
                        ThemedMenuItem {
                            objectName: "duplicateSetupMenuItem"
                            text: qsTr("Duplicate")
                            onTriggered: dialog.chooseNew(dialog.library.duplicate(dialog.library.editingId))
                        }
                        ThemedMenuItem {
                            text: qsTr("Move up")
                            visible: dialog.editable
                            height: visible ? implicitHeight : 0
                            enabled: dialog.hasShown && dialog.shown.canMoveUp
                            onTriggered: dialog.library.moveBy(dialog.library.editingId, -1)
                        }
                        ThemedMenuItem {
                            text: qsTr("Move down")
                            visible: dialog.editable
                            height: visible ? implicitHeight : 0
                            enabled: dialog.hasShown && dialog.shown.canMoveDown
                            onTriggered: dialog.library.moveBy(dialog.library.editingId, 1)
                        }
                        ThemedMenuItem {
                            objectName: "deleteSetupMenuItem"
                            text: qsTr("Delete")
                            visible: dialog.editable
                            height: visible ? implicitHeight : 0
                            onTriggered: dialog.library.remove(dialog.library.editingId)
                        }
                    }
                }
            }

            // what it is for: the same height for both kinds of setup
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: descriptionField.implicitHeight
                ThemedTextField {
                    id: descriptionField
                    objectName: "setupDescriptionField"
                    anchors.fill: parent
                    visible: dialog.editable
                    text: dialog.hasShown ? dialog.shown.description : ""
                    placeholderText: qsTr("What it's for (shown in the Setups menu)")
                    onEditingFinished: dialog.library.setDescription(dialog.library.editingId, text)
                }
                Label {
                    objectName: "builtInSetupDescription"
                    anchors.fill: parent
                    visible: !dialog.editable
                    text: dialog.hasShown ? dialog.shown.description : ""
                    color: AppTheme.textMuted
                    verticalAlignment: Text.AlignVCenter
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font.pixelSize: 12
                }
            }

            // whose it is: yours (saved as you go, changes undone), or built-in (it can't change; a copy can, and
            // it can leave the Setups menu); the same height for both
            Rectangle {
                objectName: dialog.editable ? "ownSetupStrip" : "builtInSetupStrip"
                Layout.fillWidth: true
                Layout.preferredHeight: 42
                radius: 6 * AppTheme.cornerScale
                color: AppTheme.surfaceAlternate
                border.width: 1
                border.color: AppTheme.border
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 6
                    spacing: 10
                    IconImage {
                        source: dialog.editable ? "qrc:/icons/pencil.svg" : "qrc:/icons/lock.svg"
                        sourceSize: Qt.size(14, 14)
                        color: AppTheme.textMuted
                    }
                    Label {
                        Layout.fillWidth: true
                        text: dialog.editable ? qsTr("Yours: changes are saved as you go.")
                                              : qsTr("Built-in: it can't be changed.")
                        color: AppTheme.textMuted
                        elide: Text.ElideRight
                    }
                    ThemedButton {
                        objectName: "undoSetupChangesButton"
                        visible: dialog.editable
                        text: qsTr("Undo changes")
                        onClicked: dialog.library.revert()
                    }
                    ThemedCheckBox {
                        objectName: "setupInMenuCheckBox"
                        visible: !dialog.editable
                        text: qsTr("In the Setups menu")
                        checked: dialog.hasShown && !dialog.shown.hidden
                        onToggled: dialog.library.setHidden(dialog.library.editingId, !checked)
                    }
                    ThemedButton {
                        objectName: "copyToEditButton"
                        visible: !dialog.editable
                        text: qsTr("Make a copy to edit")
                        onClicked: dialog.chooseNew(dialog.library.duplicate(dialog.library.editingId))
                    }
                }
            }

            // its parts: one page each, ticked when the setup sets it
            TabBar {
                id: pageTabs
                objectName: "setupPageTabs"
                Layout.fillWidth: true
                Layout.topMargin: 2
                currentIndex: dialog.pageIndex
                onCurrentIndexChanged: dialog.pageIndex = currentIndex
                background: Rectangle {
                    color: "transparent"
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: AppTheme.border
                    }
                }
                Repeater {
                    model: dialog.library.partPages
                    delegate: ThemedTabButton {
                        id: pageTab
                        required property var modelData
                        required property int index
                        readonly property bool included: dialog.included[pageTab.modelData.id] === true
                        objectName: "setupPage_" + pageTab.modelData.id
                        property string helpId: "setups.page"
                        leftPadding: 4
                        rightPadding: 4
                        background: Rectangle {
                            color: pageTab.hovered && !pageTab.checked ? AppTheme.controlHover : "transparent"
                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                height: 2
                                visible: pageTab.checked
                                color: AppTheme.accent
                            }
                        }
                        contentItem: RowLayout {
                            spacing: 4
                            Item {
                                Layout.fillWidth: true
                            }
                            IconImage {
                                source: pageTab.included ? "qrc:/icons/check.svg" : "qrc:/icons/minus.svg"
                                sourceSize: Qt.size(13, 13)
                                color: pageTab.included ? AppTheme.accent : AppTheme.textFaint
                            }
                            Label {
                                text: pageTab.modelData.label
                                Layout.maximumWidth: pageTab.availableWidth - 17
                                color: pageTab.included ? AppTheme.text : AppTheme.textFaint
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            Item {
                                Layout.fillWidth: true
                            }
                        }
                    }
                }
            }

            // the page: whether the setup sets this part, and what that means
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 2
                ThemedCheckBox {
                    objectName: "setupPartCheckBox_" + dialog.pageData.id
                    property string helpId: "setups.part"
                    text: dialog.pageData.sets
                    checked: dialog.ticked[dialog.pageData.id] === true
                    enabled: dialog.editable
                    onToggled: dialog.library.setPart(dialog.library.editingId, dialog.pageData.id, checked)
                }
                Label {
                    objectName: "setupPartSummary"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignRight
                    text: dialog.pageIncluded ? (dialog.shown.summaries[dialog.pageData.id] ?? "") : ""
                    color: AppTheme.textMuted
                    elide: Text.ElideRight
                    font.pixelSize: 11
                }
                Label {
                    objectName: "setupPartMeaning"
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    Layout.leftMargin: 28
                    text: dialog.ticked[dialog.pageData.id] === true ? dialog.pageData.on : dialog.pageData.off
                    color: AppTheme.textFaint
                    elide: Text.ElideRight
                    font.pixelSize: 11
                }
                // the target's page: its place and time window too, which belong to a map
                ThemedCheckBox {
                    objectName: "setupPartCheckBox_place"
                    property string helpId: "setups.place"
                    Layout.columnSpan: 2
                    Layout.topMargin: 6
                    visible: dialog.pageData.id === "target"
                    text: dialog.pageData.placeSets ?? ""
                    checked: dialog.ticked["place"] === true
                    enabled: dialog.editable
                    onToggled: dialog.library.setPart(dialog.library.editingId, "place", checked)
                }
                Label {
                    objectName: "setupPlaceMeaning"
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    Layout.leftMargin: 28
                    visible: dialog.pageData.id === "target"
                    text: dialog.ticked["place"] === true
                          ? (dialog.shown.mapName.length > 0
                             ? qsTr("Made on %1. On another map, a tab using this setup keeps its own.").arg(dialog.shown.mapName)
                             : dialog.pageData.placeOn ?? "")
                          : dialog.pageData.placeOff ?? ""
                    color: AppTheme.textFaint
                    elide: Text.ElideRight
                    font.pixelSize: 11
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: AppTheme.border
            }

            // the part's editor, while the setup sets it
            ScrollView {
                id: pageScroll
                objectName: "setupPageScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                // its scroll bar's room, kept: the editors never narrow
                rightPadding: 12
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                visible: dialog.pageIncluded

                // made again for each page and setup shown: its editors work on it
                Loader {
                    width: pageScroll.availableWidth
                    active: dialog.visible && dialog.editor !== null && dialog.pageIncluded
                    enabled: dialog.editable
                    opacity: dialog.editable ? 1 : 0.7
                    sourceComponent: dialog.pageData.id === "passes" ? passesEditor
                                   : dialog.pageData.id === "target" ? targetEditor
                                   : dialog.pageData.id === "conditions" ? conditionsEditor
                                   : dialog.pageData.id === "search" ? searchEditor
                                   : dialog.pageData.id === "end" ? endEditor
                                   : autorestartEditor
                }
            }
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: !dialog.pageIncluded
                Label {
                    objectName: "setupPartAbsent"
                    anchors.centerIn: parent
                    width: Math.min(parent.width, 360)
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: dialog.editable ? qsTr("This setup doesn't set this part. Tick it above to set it here.")
                                          : qsTr("This setup doesn't set this part.")
                    color: AppTheme.textFaint
                }
            }

            // what the setup's search would try on this tab's base run: one line
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: fontMetrics.lineSpacing
                spacing: 8
                Label {
                    text: qsTr("PREVIEW")
                    visible: dialog.previewText.length > 0
                    color: AppTheme.textFaint
                    font.pixelSize: 10
                    font.bold: true
                }
                Label {
                    objectName: "setupPreviewText"
                    Layout.fillWidth: true
                    text: dialog.previewText
                    color: AppTheme.textMuted
                    elide: Text.ElideRight
                    font.pixelSize: 11
                }
            }
        }
        Label {
            visible: !dialog.hasShown
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Choose a setup.")
            color: AppTheme.textMuted
        }
    }

    Component {
        id: passesEditor
        ColumnLayout {
            spacing: 6
            ModifierPassControls {
                Layout.fillWidth: true
                composition: setupComposition
            }
            ModifierComposition {
                id: setupComposition
                Layout.fillWidth: true
                controller: dialog.editor
                viewer: dialog.viewer
                options: dialog.editor.modifierOptions
                passes: dialog.editor.modifierPasses
            }
        }
    }
    Component {
        id: targetEditor
        AlgorithmSelector {
            title: qsTr("Target")
            comboObjectName: "setupTargetCombo"
            iconMode: true
            savedTargets: true
            options: dialog.editor.evaluationTargetOptions
            selectedId: dialog.editor.evaluationTargetId
            controller: dialog.editor
            viewer: dialog.viewer
            viewport: dialog.viewport
            onSelectionRequested: id => dialog.editor.evaluationTargetId = id
        }
    }
    Component {
        id: conditionsEditor
        ColumnLayout {
            spacing: 14
            Label {
                text: qsTr("Rules")
                font.weight: Font.DemiBold
            }
            ConditionsEditor {
                controller: dialog.editor
            }
            Label {
                text: qsTr("Anti-triggers")
                font.weight: Font.DemiBold
            }
            AntiTriggersEditor {
                controller: dialog.editor
                viewer: dialog.viewer
            }
        }
    }
    Component {
        id: searchEditor
        AlgorithmSelector {
            title: qsTr("Algorithm")
            comboObjectName: "setupSearchCombo"
            iconMode: true
            options: dialog.editor.searchAlgorithmOptions
            selectedId: dialog.editor.searchAlgorithmId
            controller: dialog.editor
            onSelectionRequested: id => dialog.editor.searchAlgorithmId = id
        }
    }
    Component {
        id: endEditor
        DurationField {
            fieldObjectName: "setupSearchEndField"
            label: qsTr("Search end")
            helpId: "search.horizon"
            value: dialog.editor.simulationHorizonMs
            running: false
            minimum: 10
            maximum: 2147481040
            dragStep: 1000
            liveScrub: false
            onEdited: value => dialog.editor.simulationHorizonMs = value
        }
    }
    Component {
        id: autorestartEditor
        AutoRestartSettings {
            controller: dialog.editor
        }
    }
}
