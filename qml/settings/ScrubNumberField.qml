import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0
import ".." as ThemeControls

ThemeControls.ThemedTextField {
    id: control
    readonly property Item inputRoot: control

    property string value: ""
    property string scrubLabel: "↔"
    // "x", "y" or "z": the axis's colour on the field's edge and its letter
    property string axis: ""
    property real dragStep: 1
    property int decimals: 0
    property bool integer: true
    property real minimum: -Number.MAX_VALUE
    property real maximum: Number.MAX_VALUE
    property real pixelsPerStep: 4
    property bool liveScrub: true
    // Cyclic fields can wrap a drag without changing typed range validation.
    property bool wrapScrub: false
    property var valueParser: null
    // A unit-aware editor may convert a calculated scalar from the shown
    // units into the same units its formatter already uses.
    property var expressionValueParser: null
    property bool validationFailed: false
    // A caller with a custom syntax can supply its own lexical grammar.
    // Integer fields round typed decimals at commit; exact integer strings
    // (including seeds beyond 2^53) never need a numeric round trip.
    property var inputPattern: null
    readonly property var ordinaryLexeme: control.inputPattern || (control.integer
        ? /^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)$/
        : /^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$/)
    inputMethodHints: Qt.ImhPreferNumbers
    readonly property var arithmeticLexeme: /^[0-9eE+*\x2f().,\s−×÷-]+$/
    validator: control.valueParser && !control.inputPattern ? null : numericLexeme
    RegularExpressionValidator {
        id: numericLexeme
        regularExpression: control.inputPattern
            ? new RegExp("(?:" + control.inputPattern.source + ")|(?:"
                         + control.arithmeticLexeme.source + ")", control.inputPattern.flags)
            : control.arithmeticLexeme
    }
    property var valueFormatter: null
    readonly property bool scrubbable: true
    readonly property bool scrubbing: scrubArea.pressed

    signal edited(string value)

    leftPadding: 30
    // (shorter in a compact panel)
    topPadding: Density.compact ? 3 : 6
    bottomPadding: Density.compact ? 3 : 6
    horizontalAlignment: TextInput.AlignRight
    selectByMouse: true

    function clampNumber(number) {
        return Math.max(control.minimum, Math.min(control.maximum, number))
    }

    function formatNumber(number) {
        let numeric = control.clampNumber(number)
        if (valueFormatter) return valueFormatter(numeric)
        if (control.integer)
            return Math.round(numeric).toString()

        let formatted = numeric.toFixed(Math.max(0, control.decimals))
        while (formatted.indexOf(".") >= 0 && formatted.endsWith("0"))
            formatted = formatted.slice(0, -1)
        if (formatted.endsWith("."))
            formatted = formatted.slice(0, -1)
        return formatted === "-0" ? "0" : formatted
    }

    // Whole numbers beyond 2^53 cannot round-trip through a JavaScript
    // number, so they are shown exactly as stored instead of reformatted.
    function isExactLargeInteger(text) {
        return control.integer && !control.valueFormatter
                && /^-?[0-9]+$/.test(text)
                && !Number.isSafeInteger(Number(text))
    }

    // A stored value the field would show changed (out of its range, or not
    // whole where a whole number is needed) is shown as stored, so what the
    // search refuses is what is seen.
    function displayValue() {
        const raw = control.pendingText.length ? control.pendingText : control.value
        if (raw.trim().length === 0)
            return raw
        if (control.isExactLargeInteger(raw))
            return raw
        const numeric = parseNumber(raw)
        if (!Number.isFinite(numeric))
            return raw
        if (!control.valueFormatter && (numeric !== control.clampNumber(numeric)
                || (control.integer && !/^-?[0-9]+$/.test(raw.trim()))))
            return raw
        return control.formatNumber(numeric)
    }

    function committedText(candidate) {
        const trimmed = candidate.trim()
        // (a field with its own grammar reads a comma itself)
        const typed = control.inputPattern && control.inputPattern.test(trimmed)
                    ? trimmed : NumberDisplay.withDecimalPoint(trimmed)
        if (typed.length === 0)
            return null
        if (control.isExactLargeInteger(typed))
            return typed
        const ordinary = control.ordinaryLexeme.test(typed)
        if (ordinary || (control.valueParser && !control.inputPattern)) {
            const numeric = parseNumber(typed)
            if (Number.isFinite(numeric))
                return control.formatNumber(numeric)
            // An ordinary clock value outside tick alignment is still
            // reported by its normal validator, not reinterpreted as math.
            if (ordinary && control.inputPattern)
                return candidate
        }

        const calculation = NumberDisplay.calculate(typed)
        if (!calculation.valid)
            return null
        const value = expressionValueParser ? expressionValueParser(calculation.value)
                     : control.valueParser ? control.valueParser(String(calculation.value))
                     : calculation.value
        return Number.isFinite(value) ? control.formatNumber(value) : null
    }

    function commitDraft() {
        if (!control.enabled || control.scrubbing || control.text === control.syncedText)
            return
        const committed = control.committedText(control.text)
        const before = control.displayValue()
        if (committed === null) {
            control.validationFailed = true
            control.text = control.shown(before)
            control.syncedText = control.text
            return
        }
        control.validationFailed = false
        if (committed !== before) {
            // Keep the accepted value visible across focus/width changes
            // until the settings owner acknowledges it.
            control.pendingText = committed
            control.edited(committed)
        }
        control.text = control.shown(control.displayValue())
        control.syncedText = control.text
    }

    function parseNumber(text) {
        return valueParser ? valueParser(text) : Number(text)
    }

    // Not being typed in, a number too long for the field loses decimals
    // first (rounded), never its whole part; typing shows it all.
    function shown(text) {
        return control.activeFocus ? text
                                   : NumberDisplay.fit(text, control.width - control.leftPadding - control.rightPadding,
                                                       control.font)
    }

    // The text the field last put there itself (not typed): while it is
    // the one shown, the value follows even during typing, so an owner that
    // stores an edit a moment later (a pass's settings) shows it then.
    property string syncedText: ""
    property string pendingText: ""

    function synchronizeText() {
        const displayed = control.shown(control.displayValue())
        if (control.scrubbing || control.text === displayed)
            return
        if (!control.activeFocus) {
            control.text = displayed
            control.syncedText = control.text
        } else if (control.text === control.syncedText) {
            control.text = control.displayValue()
            control.syncedText = control.text
        }
    }

    // the whole number while scrubbing (the field shows it fitted)
    property string scrubText: ""

    function scrubBySteps(stepCount, modifiers) {
        let step = control.dragStep
        if (!control.integer && (modifiers & Qt.ShiftModifier))
            step *= 0.1
        if (modifiers & Qt.ControlModifier)
            step *= 10

        if (control.integer && !Number.isSafeInteger(Math.round(scrubArea.startValue)))
            return
        let proposed = scrubArea.startValue + stepCount * step
        if (control.integer)
            proposed = Math.round(proposed)
        const span = control.maximum - control.minimum
        if (control.wrapScrub && span > 0 && Number.isFinite(span))
            proposed = control.minimum
                + (((proposed - control.minimum) % span) + span) % span
        const formatted = control.formatNumber(proposed)
        if (formatted === control.scrubText)
            return
        control.scrubText = formatted
        control.text = control.shown(formatted)
        if (control.liveScrub)
            control.edited(formatted)
    }

    function finishScrub() {
        if (!control.liveScrub && control.scrubText.length > 0 && control.scrubText !== control.value) {
            const scrubbed = control.scrubText
            control.scrubText = ""
            control.edited(scrubbed)
            return
        }
        control.scrubText = ""
        control.synchronizeText()
    }

    onValueChanged: {
        control.pendingText = ""
        control.synchronizeText()
    }
    onEnabledChanged: {
        if (!control.enabled) {
            control.pendingText = ""
            control.validationFailed = false
            control.text = control.shown(control.displayValue())
            control.syncedText = control.text
        }
    }
    onWidthChanged: synchronizeText()
    // Do not reformat the draft until an actual commit. Qt may report focus
    // loss before editingFinished, so we commit before fitting the text.
    onActiveFocusChanged: {
        if (control.activeFocus && !control.scrubbing) {
            control.text = control.displayValue()
            control.syncedText = control.text
        } else if (control.text === control.syncedText) {
            control.synchronizeText()
        } else {
            control.commitDraft()
        }
    }
    Component.onCompleted: {
        control.synchronizeText()
        control.syncedText = control.text
    }
    onTextEdited: control.validationFailed = false
    onEditingFinished: control.commitDraft()
    Keys.onReturnPressed: event => {
        control.commitDraft()
        event.accepted = true
    }
    Keys.onEnterPressed: event => {
        control.commitDraft()
        event.accepted = true
    }
    Keys.onEscapePressed: event => {
        if (control.text !== control.syncedText || control.validationFailed) {
            control.validationFailed = false
            control.text = control.shown(control.displayValue())
            control.syncedText = control.text
            event.accepted = true
        } else {
            event.accepted = false
        }
    }

    readonly property string validationHint: qsTr("Enter a valid number or calculation.")
    ToolTip.visible: control.validationFailed
    ToolTip.text: control.validationHint
    background: ThemeControls.ThemedFieldSurface {
        control: inputRoot
        implicitWidth: 200
        implicitHeight: Density.compact ? 26 : 34
        border.color: inputRoot.validationFailed && inputRoot.enabled
                      ? ThemeControls.AppTheme.error
                      : !inputRoot.enabled ? ThemeControls.AppTheme.border
                      : inputRoot.activeFocus ? ThemeControls.AppTheme.focus : ThemeControls.AppTheme.fieldBorder
    }

    readonly property color axisColor: axis === "x" ? "#e06c6c" : axis === "y" ? "#7ccf6a" : axis === "z" ? "#5aa0e6"
                                                                                                 : "transparent"
    Rectangle {
        visible: control.axis.length > 0
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.margins: 1
        width: 3
        radius: 1.5
        color: control.axisColor
    }

    Label {
        id: scrubHandle

        anchors.left: parent.left
        anchors.leftMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: 16
        horizontalAlignment: Text.AlignHCenter
        text: control.axis.length > 0 ? control.axis : control.scrubLabel
        color: !control.enabled ? ThemeControls.AppTheme.disabledText
               : control.axis.length > 0 ? control.axisColor : ThemeControls.AppTheme.textMuted
        font.pixelSize: 12
        font.weight: control.axis.length > 0 ? Font.Bold : Font.Normal
    }

    // the steps while dragging
    Rectangle {
        visible: control.scrubbing && scrubArea.moved
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 3
        height: 2
        radius: 1
        color: ThemeControls.AppTheme.accent
    }

    // The whole field is a handle: dragged sideways it changes the number
    // (Shift: finer, Ctrl: coarser); a click without a drag types in it. Once
    // typing, only the arrow at its left drags, and the mouse selects text.
    MouseArea {
        id: scrubArea

        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: control.activeFocus ? scrubHandle.x + scrubHandle.width + 4 : parent.width
        enabled: control.enabled
        hoverEnabled: true
        preventStealing: true
        cursorShape: Qt.SizeHorCursor

        property real startX: 0
        property real startValue: 0
        property bool moved: false

        onPressed: mouse => {
            startX = mouse.x
            moved = false
            // (from the stored number: the field may show it rounded to fit;
            // while typing, from what is typed)
            const current = control.parseNumber(control.text)
            const persisted = control.parseNumber(control.value)
            startValue = control.activeFocus && Number.isFinite(current) ? current
                    : Number.isFinite(persisted) ? persisted
                    : Number.isFinite(current) ? current : 0
        }

        onPositionChanged: mouse => {
            if (!pressed)
                return
            if (!moved && Math.abs(mouse.x - startX) < 3)
                return
            moved = true
            const steps = Math.round(
                (mouse.x - startX) / control.pixelsPerStep)
            control.scrubBySteps(steps, mouse.modifiers)
        }

        onReleased: mouse => {
            if (moved) {
                control.finishScrub()
                return
            }
            // a click: type here
            control.forceActiveFocus(Qt.MouseFocusReason)
            control.cursorPosition = control.positionAt(mouse.x, mouse.y)
        }
        onCanceled: control.synchronizeText()

        ToolTip.visible: containsMouse && !pressed && !control.activeFocus
        ToolTip.delay: 600
        ToolTip.text: qsTr("Drag sideways to change it (Shift: finer, Ctrl: coarser), or click to type")
    }
}
