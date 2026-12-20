import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "settings"

Rectangle {
    id: root

    property var viewer
    property var controller
    property var editHistory
    property string renderMode: "neutral"
    // The render module draws flat maps (the Simplified view).
    property bool simplifiedAvailable: false
    // A render module's mode, when the build ships one (empty otherwise).
    property string moduleRenderLabel: ""
    // Loading, or why that mode is not showing yet.
    property string moduleRenderStatus: ""
    // Why In-game is not in the Render list ("" when it is, or without it).
    property string moduleRenderProblem: ""
    // While it loads a map, and for how many seconds so far.
    property bool moduleRenderLoading: false
    property int moduleRenderLoadingSeconds: 0
    // Whether that mode draws the selected run's car as the game does.
    property bool moduleGameCar: true
    signal moduleGameCarRequested(bool show)
    property int currentTab: 1
    property string selectedLayerId: ""
    // The layers listed (VisualLayers, C++): rows of the tab shown, the
    // Overlays tab's time windows (the race view draws them), the layer chosen.
    VisualLayers {
        id: layers
        viewer: root.viewer
        controller: root.controller
        tab: root.currentTab
        selectedLayerId: root.selectedLayerId
    }
    readonly property var collapsedGroups: layers.collapsedGroups
    readonly property var rows: layers.rows
    readonly property var timeWindows: layers.timeWindows
    readonly property var visibleRows: layers.visibleRows
    readonly property var selectedLayer: layers.selectedLayer
    readonly property var selectedStyle: layers.selectedStyle
    readonly property bool anyThroughBlocks: layers.anyThroughBlocks

    signal renderModeRequested(string mode)

    objectName: "graphicsInspector"
    color: AppTheme.panel

    function syncRenderMode() {
        renderPicker.currentIndex = Math.max(
            0, renderPicker.indexOfValue(renderMode))
    }
    onRenderModeChanged: syncRenderMode()

    function toggleGroup(name) {
        layers.toggleGroup(name)
    }

    function styleFor(row) {
        return layers.styleFor(row, viewer ? viewer.visualStyleRevision : 0)
    }

    function change(id, property, value) {
        if (id)
            viewer.setVisualStyle(id, property, value)
    }

    function editColor(id, color) {
        colorDialog.layerId = id
        colorDialog.selectedColor = color
        colorDialog.open()
    }

    ColorDialog {
        id: colorDialog
        property string layerId: ""
        title: qsTr("Layer colour")
        onAccepted: root.change(layerId, "color", selectedColor.toString())
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.topMargin: 12
            Layout.bottomMargin: 9
            text: qsTr("Graphics")
            color: AppTheme.text
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 10
            spacing: 8

            Label {
                text: qsTr("Render")
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
            StyledComboBox {
                id: renderPicker
                objectName: "renderModeSelector"
                Layout.fillWidth: true
                enabled: root.viewer && root.viewer.loaded
                model: {
                    const modes = []
                    if (root.moduleRenderLabel.length > 0)
                        modes.push({ text: root.moduleRenderLabel, value: "module" })
                    if (root.simplifiedAvailable)
                        modes.push({ text: qsTr("Simplified"), value: "simplified" })
                    modes.push({ text: qsTr("Neutral"), value: "neutral" },
                               { text: qsTr("Collision"), value: "collision" },
                               { text: qsTr("Wireframe"), value: "wireframe" },
                               { text: qsTr("High Contrast"),
                                 value: "material-debug" })
                    return modes
                }
                textRole: "text"
                valueRole: "value"
                Component.onCompleted: root.syncRenderMode()
                onActivated: root.renderModeRequested(currentValue)
            }
        }

        ThemedCheckBox {
            objectName: "ecoModeCheckBox"
            visible: root.moduleRenderLabel.length > 0
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -6
            text: qsTr("Eco mode")
            checked: Preferences.ecoMode
            onToggled: Preferences.ecoMode = checked
        }

        Label {
            objectName: "ecoModeNote"
            visible: root.moduleRenderLabel.length > 0 && Preferences.ecoMode
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 10
            text: qsTr("%1 loads only when you pick it above, and lets go of its maps when you pick another view. The cards of tabs, TASes and History rows show runs from above instead.")
                  .arg(root.moduleRenderLabel)
                  + (Preferences.ecoModeNote.length > 0 ? " " + Preferences.ecoModeNote : "")
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        ThemedCheckBox {
            objectName: "stadiumSphereCheckBox"
            visible: root.renderMode === "wireframe" && !!root.viewer && root.viewer.stadium
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -6
            text: qsTr("The sphere around the stadium")
            checked: Preferences.stadiumSphere
            onToggled: Preferences.stadiumSphere = checked
        }

        Label {
            objectName: "moduleRenderProblem"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -4
            Layout.bottomMargin: 10
            visible: root.renderMode !== "module" && root.moduleRenderProblem.length > 0
            text: root.moduleRenderProblem
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        Label {
            objectName: "moduleRenderStatus"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -4
            Layout.bottomMargin: 10
            visible: (root.renderMode === "module" || root.renderMode === "simplified")
                     && root.moduleRenderStatus.length > 0
            text: root.moduleRenderLoading
                  ? root.moduleRenderStatus + " "
                    + Math.floor(root.moduleRenderLoadingSeconds / 60) + ":"
                    + String(root.moduleRenderLoadingSeconds % 60).padStart(2, "0")
                  : root.moduleRenderStatus
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        ProgressBar {
            objectName: "moduleRenderLoading"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -6
            Layout.bottomMargin: 4
            visible: root.renderMode === "module" && root.moduleRenderLoading
            indeterminate: true
        }

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 10
            visible: root.renderMode === "module" && root.moduleRenderLoading
            text: qsTr("The first time a map is shown, its lighting is baked: this can take a few minutes.")
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        ThemedCheckBox {
            objectName: "moduleGameCar"
            visible: root.renderMode === "module"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.topMargin: -4
            Layout.bottomMargin: 8
            text: qsTr("Game car for the selected run")
            checked: root.moduleGameCar
            onToggled: root.moduleGameCarRequested(checked)
        }

        TabBar {

            // On glass: no band behind the tabs.

            background: Item {}
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.bottomMargin: 8
            currentIndex: root.currentTab
            onCurrentIndexChanged: root.currentTab = currentIndex

            ThemedTabButton { text: qsTr("Runs") }
            ThemedTabButton { text: qsTr("Overlays") }
            ThemedTabButton { text: qsTr("Targets") }
        }

        ThemedCheckBox {
            objectName: "tabGhostsCheckBox"
            visible: root.currentTab === 0
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 4
            text: qsTr("Show other tabs on this map as ghosts")
            checked: Preferences.tabGhosts
            onToggled: Preferences.tabGhosts = checked
        }

        ThemedCheckBox {
            objectName: "togetherCarsCheckBox"
            visible: root.currentTab === 0
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 4
            text: qsTr("Show the others in TAS together as cars")
            checked: Preferences.togetherCars
            onToggled: Preferences.togetherCars = checked
        }

        ThemedCheckBox {
            objectName: "checkpointNumbersCheckBox"
            visible: root.currentTab === 1
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 4
            text: qsTr("Checkpoint numbers over the race view")
            checked: Preferences.checkpointNumbers
            onToggled: Preferences.checkpointNumbers = checked
        }

        ThemedCheckBox {
            objectName: "targetMouseEditingLock"
            visible: root.currentTab === 2
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 4
            text: qsTr("Lock target dragging")
            checked: root.controller && Preferences.targetMouseEditingLocked
            onToggled: Preferences.targetMouseEditingLocked = checked
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 4
            spacing: 4
            Label {
                Layout.fillWidth: true
                text: qsTr("Name")
                color: AppTheme.textMuted
                font.pixelSize: 10
            }
            Label { text: qsTr("Vis"); color: AppTheme.textMuted;
                    font.pixelSize: 10 }
            Label { text: qsTr("Colour"); color: AppTheme.textMuted;
                    font.pixelSize: 10 }
            Label { text: qsTr("X-ray"); color: AppTheme.textMuted;
                    font.pixelSize: 10 }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: AppTheme.border
        }

        ScrollView {
            id: layerScroll
            objectName: "graphicsLayerList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 88
            Layout.preferredHeight: root.height * 0.30
            contentWidth: availableWidth
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            Column {
                width: layerScroll.availableWidth

                Repeater {
                    model: root.visibleRows

                    delegate: Item {
                        id: rowItem
                        required property var modelData
                        readonly property var rowStyle:
                            root.styleFor(modelData)
                        width: parent.width
                        height: modelData.group ? 27 : 33

                        Rectangle {
                            anchors.fill: parent
                            visible: !rowItem.modelData.group
                            color: root.selectedLayer
                                   && root.selectedLayer.id ===
                                      rowItem.modelData.id
                                   ? AppTheme.selection : "transparent"
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 1
                            color: AppTheme.border
                            opacity: 0.4
                        }
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: rowItem.modelData.group
                                ? 32 : 20
                            anchors.right: rowControls.left
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            text: rowItem.modelData.name
                            color: rowItem.modelData.group
                                   ? AppTheme.text : AppTheme.textMuted
                            font.pixelSize: rowItem.modelData.group ? 11 : 10
                            font.weight: rowItem.modelData.group
                                         ? Font.DemiBold : Font.Normal
                            elide: Text.ElideRight
                        }
                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            ToolTip.visible: containsMouse
                                             && !rowItem.modelData.group
                            ToolTip.delay: 600
                            ToolTip.text: rowItem.modelData.name
                            onClicked: {
                                if (rowItem.modelData.group)
                                    root.toggleGroup(rowItem.modelData.name)
                                else
                                    root.selectedLayerId = rowItem.modelData.id
                            }
                        }
                        ThemedIconButton {
                            anchors.left: parent.left
                            anchors.leftMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            visible: rowItem.modelData.group === true
                            width: 22
                            height: 22
                            icon.source: root.collapsedGroups[
                                rowItem.modelData.name]
                                ? "qrc:/icons/chevron-right.svg"
                                : "qrc:/icons/chevron-down.svg"
                            icon.width: 13
                            icon.height: 13
                            background: Item {}
                            ToolTip.visible: hovered
                            ToolTip.text: root.collapsedGroups[
                                rowItem.modelData.name]
                                ? qsTr("Expand group") : qsTr("Collapse group")
                            onClicked: root.toggleGroup(rowItem.modelData.name)
                        }
                        Row {
                            id: rowControls
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 3
                            visible: !rowItem.modelData.group

                            ThemedIconButton {
                                width: 26
                                height: 26
                                icon.source: rowItem.rowStyle.visible
                                    ? "qrc:/icons/eye.svg"
                                    : "qrc:/icons/eye-off.svg"
                                icon.width: 14
                                icon.height: 14
                                ToolTip.visible: hovered
                                ToolTip.text: rowItem.rowStyle.visible
                                    ? qsTr("Hide layer")
                                    : qsTr("Show layer")
                                Accessible.name: ToolTip.text
                                onClicked: root.change(rowItem.modelData.id,
                                                       "visible",
                                                       !rowItem.rowStyle.visible)
                            }
                            ThemedButton {
                                width: 26
                                height: 26
                                padding: 5
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Choose layer colour")
                                Accessible.name: ToolTip.text
                                onClicked: root.editColor(
                                    rowItem.modelData.id,
                                    rowItem.rowStyle.color)
                                background: Rectangle {
                                    radius: 4
                                    color: AppTheme.control
                                    border.width: 1
                                    border.color: AppTheme.borderStrong
                                    Rectangle {
                                        anchors.fill: parent
                                        anchors.margins: 6
                                        radius: 2
                                        color: rowItem.rowStyle.color
                                    }
                                }
                            }
                            ThemedIconButton {
                                width: 26
                                height: 26
                                selected: rowItem.rowStyle.throughBlocks
                                icon.source: "qrc:/icons/box.svg"
                                icon.width: 14
                                icon.height: 14
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Draw through blocks")
                                Accessible.name: ToolTip.text
                                onClicked: root.change(
                                    rowItem.modelData.id, "throughBlocks",
                                    !rowItem.rowStyle.throughBlocks)
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: AppTheme.border
        }

        ScrollView {
            id: layerEditorScroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 120
            contentWidth: availableWidth
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            visible: root.selectedLayer !== null

        ColumnLayout {
            objectName: "graphicsLayerEditor"
            x: 12
            width: layerEditorScroll.availableWidth - 24
            spacing: 5

            Label {
                Layout.fillWidth: true
                text: root.selectedLayer ? root.selectedLayer.name : ""
                color: AppTheme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
            ThemedSwitch {
                text: qsTr("Visible")
                checked: root.selectedStyle.visible
                onToggled: root.change(root.selectedLayer.id,
                                       "visible", checked)
            }
            ThemedSwitch {
                text: qsTr("Draw through blocks")
                checked: root.selectedStyle.throughBlocks
                onToggled: root.change(root.selectedLayer.id,
                                       "throughBlocks", checked)
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Colour"); color: AppTheme.textMuted;
                        Layout.fillWidth: true }
                ThemedButton {
                    Layout.preferredWidth: 66
                    Layout.preferredHeight: 28
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Choose layer colour")
                    onClicked: root.editColor(root.selectedLayer.id,
                                              root.selectedStyle.color)
                    background: Rectangle {
                        color: AppTheme.control
                        border.width: 1
                        border.color: AppTheme.borderStrong
                        radius: 4
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 6
                            color: root.selectedStyle.color
                            radius: 2
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: root.selectedLayer
                         && root.selectedLayer.kind !== "car"
                         && root.selectedLayer.kind !== "target"
                Label { text: qsTr("Width"); color: AppTheme.textMuted;
                        Layout.preferredWidth: 52 }
                ThemedSlider {
                    Layout.fillWidth: true
                    from: 0.5
                    to: 20
                    value: root.selectedStyle.width
                    onPressedChanged: {
                        if (!root.editHistory) return
                        if (pressed) root.editHistory.beginGesture()
                        else root.editHistory.endGesture()
                    }
                    onMoved: root.change(root.selectedLayer.id,
                                         "width", value)
                }
                SliderValueField {
                    objectName: "graphicsWidthField"
                    Layout.preferredWidth: 68
                    value: String(root.selectedStyle.width)
                    from: 0.5
                    to: 20
                    displayDecimals: 2
                    horizontalAlignment: TextInput.AlignLeft
                    suffix: "px"
                    accessibleName: qsTr("Layer width")
                    onEdited: value => root.change(root.selectedLayer.id,
                                                    "width", Number(value))
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Opacity"); color: AppTheme.textMuted;
                        Layout.preferredWidth: 52 }
                ThemedSlider {
                    Layout.fillWidth: true
                    from: 0
                    to: 100
                    value: root.selectedStyle.opacity * 100
                    onPressedChanged: {
                        if (!root.editHistory) return
                        if (pressed) root.editHistory.beginGesture()
                        else root.editHistory.endGesture()
                    }
                    onMoved: root.change(root.selectedLayer.id,
                                         "opacity", value / 100)
                }
                SliderValueField {
                    Layout.preferredWidth: 58
                    value: String(Math.round(root.selectedStyle.opacity
                                             * 100))
                    from: 0
                    to: 100
                    integer: true
                    suffix: "%"
                    accessibleName: qsTr("Layer opacity")
                    onEdited: value => root.change(root.selectedLayer.id,
                                                    "opacity",
                                                    Number(value) / 100)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Line pattern"); color: AppTheme.textMuted;
                        Layout.fillWidth: true }
                StyledComboBox {
                    Layout.preferredWidth: 125
                    enabled: root.selectedLayer
                             && (root.selectedLayer.kind === "window"
                                 || root.selectedLayer.kind === "condition")
                    model: [{ text: qsTr("Solid"), value: "solid" },
                            { text: qsTr("Dashed"), value: "dash" }]
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: indexOfValue(
                        root.selectedStyle.linePattern)
                    onActivated: root.change(root.selectedLayer.id,
                                             "linePattern", currentValue)
                }
            }
        }
        }
    }
}
