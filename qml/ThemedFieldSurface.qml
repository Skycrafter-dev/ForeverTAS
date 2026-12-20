import QtQuick

// Shared well for single-line, multi-line and numeric inputs. The editor
// itself remains the native Qt input (IME, undo, selection, cursor and focus).
Rectangle {
    required property Item control
    radius: AppTheme.controlRadius
    color: control.enabled ? AppTheme.field : AppTheme.disabledSurface
    border.width: control.activeFocus ? 2 : 1
    border.color: !control.enabled ? AppTheme.border : control.activeFocus ? AppTheme.focus : AppTheme.fieldBorder
}
