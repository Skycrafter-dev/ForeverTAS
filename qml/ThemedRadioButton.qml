import QtQuick
import QtQuick.Controls

// A choice among a few, drawn like ThemedCheckBox with a round mark.
RadioButton {
    id: control

    readonly property bool themedControl: true
    readonly property color effectiveIndicatorColor:
        !enabled ? AppTheme.disabledSurface
        : down ? AppTheme.controlPressed
        : hovered ? AppTheme.controlHover : AppTheme.surface
    readonly property color effectiveBorderColor:
        !enabled ? AppTheme.border
        : activeFocus ? AppTheme.focus
        : checked ? AppTheme.accentBorder : AppTheme.borderStrong
    readonly property color effectiveTextColor:
        enabled ? AppTheme.text : AppTheme.disabledText

    hoverEnabled: true
    spacing: 8
    implicitHeight: 30

    indicator: Rectangle {
        implicitWidth: 18
        implicitHeight: 18
        x: control.leftPadding
        y: Math.round((control.height - height) / 2)
        radius: width / 2
        color: control.effectiveIndicatorColor
        border.width: control.activeFocus ? 2 : 1
        border.color: control.effectiveBorderColor

        Rectangle {
            anchors.centerIn: parent
            width: 8
            height: 8
            radius: 4
            visible: control.checked
            color: control.enabled ? AppTheme.accent : AppTheme.disabledText
        }
    }

    contentItem: Label {
        leftPadding: control.indicator.width + control.spacing
        text: control.text
        font: control.font
        color: control.effectiveTextColor
        verticalAlignment: Text.AlignVCenter
        wrapMode: Text.Wrap
    }
}
