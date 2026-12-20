import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0

SpinBox {
    id: spin
    readonly property bool themedControl: true
    implicitWidth: 110
    implicitHeight: Density.compact ? 26 : 34
    palette.text: enabled ? AppTheme.text : AppTheme.disabledText
    palette.highlight: AppTheme.selection
    palette.highlightedText: AppTheme.text
    background: ThemedFieldSurface { control: spin }

    // Keep Qt's editable TextInput, locale/validator, auto-repeat, keyboard
    // and mirrored hit targets. Only draw the indicators in the common style.
    component StepMark: Rectangle {
        required property bool increment
        readonly property bool directionEnabled: enabled
        readonly property bool held: increment ? spin.up.pressed : spin.down.pressed
        readonly property bool over: increment ? spin.up.hovered : spin.down.hovered
        implicitWidth: 25
        implicitHeight: 26
        y: 1
        height: spin.height - 2
        x: (increment !== spin.mirrored) ? spin.width - width - 1 : 1
        radius: Math.max(0, AppTheme.controlRadius - 1)
        color: !directionEnabled ? "transparent" : held ? AppTheme.controlPressed : over ? AppTheme.controlHover : AppTheme.control
        Rectangle {
            anchors.centerIn: parent
            width: 10; height: 1
            color: parent.directionEnabled ? AppTheme.text : AppTheme.disabledText
        }
        Rectangle {
            anchors.centerIn: parent
            width: 1; height: 10
            visible: parent.increment
            color: parent.directionEnabled ? AppTheme.text : AppTheme.disabledText
        }
    }
    up.indicator: StepMark { increment: true }
    down.indicator: StepMark { increment: false }
}
