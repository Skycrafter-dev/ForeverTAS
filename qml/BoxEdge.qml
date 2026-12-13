import QtQuick
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// The bottom edge of a text box, placed right after the box in its column:
// drag it to make the box taller or shorter. The height is remembered by
// name; a double-click gives the box its usual height back. The box takes
// its height from boxHeight, and gives back the column's spacing that the
// edge adds (Layout.bottomMargin: -spacing).
Item {
    id: root

    // what the height is remembered as
    required property string name
    required property real usualHeight
    // the box: the edge shows when it does
    property Item box: null
    property real minimumHeight: 48
    property real boxHeight: Preferences.boxHeight(name, usualHeight)
    property real pressHeight: 0
    property real pressY: 0
    property bool dragged: false

    visible: box === null || box.visible
    Layout.fillWidth: true
    Layout.preferredHeight: 0
    z: 1

    MouseArea {
        id: edge
        objectName: root.objectName.length > 0 ? root.objectName + "Handle" : ""
        property string helpId: "boxEdge"
        anchors.left: parent.left
        anchors.right: parent.right
        y: -4
        height: 10
        hoverEnabled: true
        preventStealing: true
        cursorShape: Qt.SizeVerCursor
        onPressed: mouse => {
            root.pressHeight = root.boxHeight
            root.pressY = mapToItem(null, mouse.x, mouse.y).y
            root.dragged = false
        }
        onPositionChanged: mouse => {
            if (!pressed) return
            root.dragged = true
            root.boxHeight = Math.max(root.minimumHeight,
                                      root.pressHeight + mapToItem(null, mouse.x, mouse.y).y - root.pressY)
        }
        onReleased: if (root.dragged) Preferences.setBoxHeight(root.name, root.boxHeight)
        onDoubleClicked: {
            root.boxHeight = root.usualHeight
            Preferences.setBoxHeight(root.name, 0)
        }
    }

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        y: -2
        width: 28
        height: 3
        radius: 1.5
        color: edge.pressed || edge.containsMouse ? AppTheme.focus : AppTheme.borderStrong
    }
}
