import QtQuick
import ForeverTAS.Viewer 1.0

// Save semantic column keys, not display indices or titles. Keys for
// momentarily absent columns survive, so another target cannot erase them.
QtObject {
    id: root
    required property string tableId
    required property var availableColumns
    readonly property string settingsKey: "resultColumns/v1/" + tableId
    property var columnPreferences: ({ order: [], hidden: [] })
    readonly property var displayColumns: orderedColumns().filter(c => !columnPreferences.hidden.includes(c.key))

    function restoreColumns() {
        let saved = {}
        try {
            const raw = JSON.parse(String(Preferences.uiSetting(settingsKey, "{}")))
            if (raw && typeof raw === "object") saved = raw
        } catch (error) {
            // Older/invalid preferences must not hide values.
        }
        const keys = list => Array.isArray(list) ? [...new Set(list.filter(k => typeof k === "string"))] : []
        columnPreferences = { order: keys(saved.order), hidden: keys(saved.hidden) }
    }
    onSettingsKeyChanged: restoreColumns()
    Component.onCompleted: restoreColumns()
    property Connections layoutUpdates: Connections {
        target: Preferences
        function onUiSettingChanged(key) {
            if (key === root.settingsKey) root.restoreColumns()
        }
    }
    function orderedKeys() {
        const keys = columnPreferences.order.slice()
        for (const col of availableColumns) if (!keys.includes(col.key)) keys.push(col.key)
        return keys
    }
    function orderedColumns() {
        return orderedKeys().map(key => availableColumns.find(c => c.key === key)).filter(c => c !== undefined)
    }
    function saveColumns(order, hidden) {
        Preferences.setUiSetting(settingsKey, JSON.stringify({ order: order, hidden: hidden }))
    }
    function toggleColumn(key) {
        if (!availableColumns.some(c => c.key === key)) return
        const hidden = columnPreferences.hidden.slice()
        const previous = hidden.indexOf(key)
        if (previous === -1) hidden.push(key)
        else hidden.splice(previous, 1)
        saveColumns(columnPreferences.order, hidden)
    }
    function moveColumn(key, slot) {
        const before = displayColumns[slot]?.key ?? ""
        if (!key || key === before || displayColumns.findIndex(c => c.key === key) + 1 === slot) return
        const keys = orderedKeys().filter(k => k !== key)
        keys.splice(before ? keys.indexOf(before) : keys.length, 0, key)
        saveColumns(keys, columnPreferences.hidden)
    }

}
