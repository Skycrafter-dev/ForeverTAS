import QtQuick
import QtQml.Models

GlassMenu {
    id: columnsMenu
    required property TableColumnLayout columnLayout
    objectName: "resultColumnMenu"
    Instantiator {
        model: columnLayout.availableColumns.length
        delegate: ThemedMenuItem {
            required property int index
            readonly property var column: columnLayout.availableColumns[index]
            objectName: "toggleResultColumn_" + (column?.id ?? "")
            text: column?.label ?? ""
            showMark: true
            marked: !columnLayout.columnPreferences.hidden.includes(column?.key)
            onTriggered: if (column) columnLayout.toggleColumn(column.key)
        }
        onObjectAdded: (index, item) => columnsMenu.insertItem(index, item)
        onObjectRemoved: (index, item) => columnsMenu.removeItem(item)
    }
    ThemedMenuItem {
        objectName: "resetResultColumns"
        text: qsTr("Reset columns")
        enabled: columnLayout.columnPreferences.order.length > 0 || columnLayout.columnPreferences.hidden.length > 0
        onTriggered: columnLayout.saveColumns([], [])
    }
}
