import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: root
    readonly property alias voiceControl: control

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property var options: []
    property string value
    property bool running: false
    property string comboObjectName: ""
    signal selected(string value)

    Layout.fillWidth: true
    spacing: 12

    function valueIndex() {
        for (let index = 0; index < options.length; ++index) {
            if (options[index].value === value)
                return index
        }
        return -1
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Label {
            Layout.fillWidth: true
            text: root.label
            wrapMode: Text.WordWrap
        }
    }

    StyledComboBox {
        id: control
        objectName: root.comboObjectName
        Layout.preferredWidth: 160
        model: root.options
        textRole: "label"
        valueRole: "value"
        selectedIndex: root.valueIndex()
        enabled: !root.running
        onActivated: selectedIndex =>
            root.selected(valueAt(selectedIndex).toString())
    }
}
