import QtQuick
import QtQuick.Controls
import ".." as ThemeControls

ComboBox {
    id: control

    // Keep model-owned selections independent of currentIndex, which user
    // picks write (and a new model resets): bind one of these, never
    // currentIndex. selectedIndex is for a list without distinct values.
    property var selectedValue: undefined
    property var selectedIndex: undefined
    // set once it is dropped (another settings page takes its place): a call
    // queued before that must not touch the dropped list
    property bool dropped: false
    Component.onDestruction: dropped = true
    function synchronizeSelection() {
        if (dropped)
            return
        if (selectedValue !== undefined)
            currentIndex = indexOfValue(selectedValue)
        else if (selectedIndex !== undefined)
            currentIndex = selectedIndex
    }
    onSelectedValueChanged: synchronizeSelection()
    onSelectedIndexChanged: synchronizeSelection()
    onModelChanged: { Qt.callLater(synchronizeSelection); refreshIfOpen() }
    onCountChanged: { Qt.callLater(synchronizeSelection); refreshIfOpen() }
    Component.onCompleted: synchronizeSelection()

    // An option clicked. (Not in the option itself: a new list, or the popup
    // closed, drops it before its own code is through.)
    function pick(index) {
        currentIndex = index
        activated(index)
        popup.close()
        // (a pick its owner refused is not shown)
        Qt.callLater(synchronizeSelection)
    }

    // Only measure when opening (or when an open model changes); a closed
    // combobox in a busy settings panel should cost nothing per frame.
    property string helpTip: ""
    readonly property string closedTip: closedLabel.truncated ? displayText : helpTip
    ToolTip.visible: hovered && !popup.visible && closedTip.length > 0
    ToolTip.delay: 350
    ToolTip.text: closedTip
    FontMetrics { id: optionMetrics; font: control.font }
    function refreshOpenWidth() {
        let widest = 0
        for (let i = 0; i < count; ++i) {
            const lines = textAt(i).split("\n")
            for (const line of lines)
                widest = Math.max(widest, optionMetrics.advanceWidth(line), optionMetrics.boundingRect(line).width)
        }
        // Both insets, plus clearance for a vertical scrollbar.
        popup.measuredWidth = Math.ceil(widest) + 2 * 11 + 16 + popup.leftPadding + popup.rightPadding + 2
        popup.sceneLeft = control.mapToItem(null, 0, 0).x
    }
    function refreshIfOpen() { if (popup && popup.visible) Qt.callLater(refreshOpenWidth) }
    onFontChanged: refreshIfOpen()
    onTextRoleChanged: refreshIfOpen()
    Connections {
        ignoreUnknownSignals: true
        target: control.model && typeof control.model.dataChanged === "function" ? control.model : null
        function onDataChanged() { control.refreshIfOpen() }
    }

    property int guidedOptionIndex: -1
    function openGuidedOption(index) {
        if (!enabled || popup.visible || index < 0 || index >= count)
            return false
        guidedOptionIndex = index
        popup.open()
        if (index >= 9)
            optionList.positionViewAtIndex(index, ListView.Contain)
        return true
    }
    function guidedOptionItem(index) {
        if (!popup.visible || guidedOptionIndex !== index)
            return null
        return optionList.itemAtIndex(index)
    }
    function activateGuidedOption(index, previewOnly) {
        if (!guidedOptionItem(index))
            return false
        // Same native activation signal as a human selecting a delegate.
        currentIndex = index
        if (!previewOnly)
            activated(index)
        closeGuidedOption()
        return true
    }
    function closeGuidedOption() {
        if (guidedOptionIndex < 0)
            return
        guidedOptionIndex = -1
        popup.close()
    }

    readonly property bool slotStyled: true
    readonly property bool themedControl: true
    readonly property color effectiveBackgroundColor:
        !enabled ? ThemeControls.AppTheme.disabledSurface
        : pressed ? ThemeControls.AppTheme.controlPressed
        : hovered ? ThemeControls.AppTheme.controlHover
                  : ThemeControls.AppTheme.surface
    readonly property color effectiveBorderColor:
        !enabled ? ThemeControls.AppTheme.border
        : popup.visible ? ThemeControls.AppTheme.accent
        : activeFocus ? ThemeControls.AppTheme.focus
                      : ThemeControls.AppTheme.border
    readonly property color effectiveTextColor:
        enabled ? ThemeControls.AppTheme.text
                : ThemeControls.AppTheme.disabledText

    hoverEnabled: true
    implicitHeight: 36
    leftPadding: 12
    rightPadding: 38

    delegate: ThemeControls.ThemedItemDelegate {
        id: optionDelegate

        required property int index

        width: control.popup.availableWidth
        height: Math.max(36, Math.ceil(optionLabel.implicitHeight) + 12)
        leftPadding: mirrored ? 27 : 11
        rightPadding: mirrored ? 11 : 27
        font: control.font
        text: control.textAt(index)
        highlighted: control.highlightedIndex === index
        hoverEnabled: true
        onClicked: control.pick(index)

        contentItem: Text {
            id: optionLabel
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: optionDelegate.text
            color: optionDelegate.effectiveTextColor
            font: optionDelegate.font
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideNone
        }

    }

    contentItem: Text {
        id: closedLabel
        maximumLineCount: 1
        textFormat: Text.PlainText
        objectName: control.objectName.length > 0
                    ? control.objectName + "Content"
                    : "styledComboContent"
        text: control.displayText
        color: control.effectiveTextColor
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    indicator: Item {
        width: 18
        height: 18
        x: control.width - width - 11
        y: Math.round((control.height - height) / 2)

        Rectangle {
            width: 7
            height: 1.5
            x: 2.5
            y: 8
            radius: 1
            rotation: 42
            color: control.enabled
                   ? ThemeControls.AppTheme.textMuted
                   : ThemeControls.AppTheme.disabledText
        }

        Rectangle {
            width: 7
            height: 1.5
            x: 8.5
            y: 8
            radius: 1
            rotation: -42
            color: control.enabled
                   ? ThemeControls.AppTheme.textMuted
                   : ThemeControls.AppTheme.disabledText
        }
    }

    background: Rectangle {
        radius: 7 * ThemeControls.AppTheme.cornerScale
        color: control.effectiveBackgroundColor
        border.width: control.popup.visible || control.activeFocus ? 2 : 1
        border.color: control.effectiveBorderColor
    }

    popup: Popup {
        objectName: control.objectName.length > 0
                    ? control.objectName + "Popup"
                    : "styledComboPopup"
        // Below the field, or above it when there is more room there (a
        // field near the window's bottom).
        property real measuredWidth: 0
        property real sceneLeft: 0
        property real roomBelow: 0
        property real roomAbove: 0
        // at most about twelve options; the rest scroll
        readonly property real wantedHeight:
            Math.min(contentItem.implicitHeight, 12.5 * 36)
            + topPadding + bottomPadding
        readonly property bool opensAbove:
            wantedHeight > roomBelow && roomAbove > roomBelow
        onOpened: {
            if (control.guidedOptionIndex >= 0)
                optionList.positionViewAtIndex(control.guidedOptionIndex, ListView.Contain)
        }
        onClosed: control.guidedOptionIndex = -1
        onAboutToShow: {
            control.refreshOpenWidth()
            const top = control.mapToItem(null, 0, 0).y
            roomAbove = Math.max(0, top + 1 - topMargin)
            roomBelow = Math.max(0, control.Window.height
                                    - (top + control.height - 1)
                                    - bottomMargin)
        }
        y: opensAbove ? 1 - height : control.height - 1
        width: Math.min(Math.max(control.width, measuredWidth),
                        Math.max(0,control.Window.width - leftMargin - rightMargin))
        // Expand leftward near the right window edge, not beyond the screen.
        x: Math.max(leftMargin - sceneLeft,
                    Math.min(control.mirrored ? control.width - width : 0,
                             control.Window.width - rightMargin - width - sceneLeft))
        implicitHeight: Math.min(wantedHeight,
                                 opensAbove ? roomAbove : roomBelow)
        topMargin: 8
        bottomMargin: 8
        leftMargin: 8
        rightMargin: 8
        padding: 4

        contentItem: ListView {
            id: optionList
            objectName: control.objectName.length > 0
                        ? control.objectName + "PopupList"
                        : "styledComboPopupList"
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            // (the highlight goes at once: moved smoothly, the window was drawn again all along, as in menus)
            highlightMoveDuration: 0
            highlightResizeDuration: 0
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            ScrollBar.vertical: ScrollBar {
                policy: ScrollBar.AsNeeded
            }
            // the wheel as in the panels: a notch is about three options
            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: event => {
                    const delta = event.pixelDelta.y !== 0
                        ? event.pixelDelta.y * 2.5 : event.angleDelta.y
                    optionList.contentY = Math.max(
                        0, Math.min(optionList.contentHeight - optionList.height,
                                    optionList.contentY - delta))
                    event.accepted = true
                }
            }
        }

        background: ThemeControls.GlassPopupBackground {
            radius: 10 * ThemeControls.AppTheme.cornerScale
            shadowRadius: 18
            shadowOffset: 8
        }
    }
}
