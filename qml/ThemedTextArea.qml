import QtQuick
import QtQuick.Controls

TextArea {
    id: fieldControl
    readonly property bool themedControl: true
    color: enabled ? AppTheme.text : AppTheme.disabledText
    placeholderTextColor: AppTheme.textFaint
    selectionColor: AppTheme.selection
    selectedTextColor: AppTheme.text
    background: ThemedFieldSurface {
        control: fieldControl
        
    }
}
