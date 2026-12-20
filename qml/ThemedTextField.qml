import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0

TextField {
    id: fieldControl
    readonly property bool themedControl: true
    color: enabled ? AppTheme.text : AppTheme.disabledText
    placeholderTextColor: AppTheme.textFaint
    selectionColor: AppTheme.selection
    selectedTextColor: AppTheme.text
    background: ThemedFieldSurface {
        control: fieldControl
        implicitWidth: 200; implicitHeight: Density.compact ? 26 : 34
    }
}
