import QtQuick
import QtQuick.Controls

TextArea {
    id: fieldControl
    readonly property bool themedControl: true
    color: enabled ? AppTheme.text : AppTheme.disabledText
    placeholderTextColor: AppTheme.textFaint
    selectionColor: AppTheme.selection
    selectedTextColor: AppTheme.text
    // Qt's TextEdit can keep the pre-edit x after Up/Down → type
    // → Up/Down. Remember the column for consecutive vertical
    // moves only; edits and explicit moves start from the new caret.
    property real verticalX: NaN
    property bool movingVertically: false
    function moveVertically(direction, selecting) {
        const caret = positionToRectangle(cursorPosition)
        if (!Number.isFinite(verticalX))
            verticalX = caret.x
        const y = caret.y + caret.height * (0.5 + direction)
        const next = positionAt(verticalX, y)
        if (next < 0 || (next - cursorPosition) * direction <= 0)
            return
        const anchor = cursorPosition === selectionStart ? selectionEnd : selectionStart
        movingVertically = true
        if (selecting)
            select(anchor, next)
        else {
            cursorPosition = next
            deselect()
        }
        movingVertically = false
    }
    onCursorPositionChanged: {
        if (!movingVertically)
            verticalX = NaN
    }
    onSelectionStartChanged: {
        if (!movingVertically)
            verticalX = NaN
    }
    onSelectionEndChanged: {
        if (!movingVertically)
            verticalX = NaN
    }
    onTextChanged: verticalX = NaN
    Keys.onPressed: event => {
        if (!inputMethodComposing
                && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                && !(event.modifiers & ~(Qt.ShiftModifier | Qt.KeypadModifier))) {
            moveVertically(event.key === Qt.Key_Up ? -1 : 1,
                           !!(event.modifiers & Qt.ShiftModifier))
            event.accepted = true
        }
    }
    background: ThemedFieldSurface {
        control: fieldControl
    }
}
