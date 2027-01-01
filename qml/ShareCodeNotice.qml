import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A short notice at the bottom of the window: what was copied (and its
// length), a run code being made, a code that could not be used. It goes
// away by itself; a click closes it.
Popup {
    id: notice
    objectName: "shareCodeNotice"
    property string text: ""
    property bool warning: false
    // shown until it is closed
    property bool stays: false
    // a run code being made: shown until it is done
    property bool busy: false

    function show(message, isWarning) {
        text = message
        warning = isWarning === true
        open()
        if (stays) hideTimer.stop()
        else hideTimer.restart()
    }

    modal: false
    focus: false
    closePolicy: Popup.NoAutoClose
    padding: 12
    width: Math.min(520, (parent ? parent.width : 520) - 32)
    x: parent ? (parent.width - width) / 2 : 0
    y: parent ? parent.height - height - 28 : 0
    background: GlassPopupBackground {}

    onBusyChanged: {
        if (busy) {
            hideTimer.stop()
            open()
        } else {
            hideTimer.restart()
        }
    }

    Timer {
        id: hideTimer
        interval: notice.text.length > 90 ? 9000 : 5000
        onTriggered: notice.close()
    }

    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight
        MouseArea {
            anchors.fill: parent
            onClicked: notice.close()
        }
        RowLayout {
            id: row
            anchors.fill: parent
            spacing: 10
            BusyIndicator {
                visible: notice.busy
                running: notice.busy
                Layout.preferredWidth: 20
                Layout.preferredHeight: 20
            }
            Label {
                objectName: "shareCodeNoticeText"
                Layout.fillWidth: true
                text: notice.busy ? qsTr("Making the run code: replaying the run...") : notice.text
                color: notice.warning ? AppTheme.warning : AppTheme.text
                wrapMode: Text.WordWrap
            }
        }
    }
}
