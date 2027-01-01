import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// The guided first run over the window (Guide, C++): a ring around the
// control a step is about, the step's card beside it, and on a first launch
// the offer to start it. Nothing else here takes the pointer.
// (in the window's own pixels, as Guide's places are: the cards are drawn
// at the interface's size)
Item {
    id: root
    anchors.fill: parent
    z: 1000
    // in the window only while there is something to show; the pointer
    // goes through it (PanelWheelRedirector), but for the cards
    visible: Guide.active || offering
    property bool pointerTransparent: true

    readonly property bool offering: !Guide.offered && !Guide.active

    // the ring
    Rectangle {
        id: ring
        objectName: "guideRing"
        property bool pointerTransparent: true
        visible: Guide.active && Guide.highlight.width > 0
        x: Guide.highlight.x - 7
        y: Guide.highlight.y - 7
        width: Guide.highlight.width + 14
        height: Guide.highlight.height + 14
        radius: 12 * AppTheme.cornerScale
        color: "transparent"
        border.width: 3
        border.color: AppTheme.accent
        Behavior on x { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        Behavior on y { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        Behavior on width { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        Behavior on height { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -6
            radius: parent.radius + 6
            property bool pointerTransparent: true
            color: "transparent"
            border.width: 6
            border.color: AppTheme.accentSoft
        }
        SequentialAnimation on opacity {
            running: ring.visible
            loops: Animation.Infinite
            NumberAnimation { to: 0.45; duration: 800; easing.type: Easing.InOutSine }
            NumberAnimation { to: 1.0; duration: 800; easing.type: Easing.InOutSine }
        }
    }

    // the step's card
    Rectangle {
        id: card
        objectName: "guideCard"
        visible: Guide.active
        width: 390
        height: content.implicitHeight + 36
        scale: AppTheme.zoom
        transformOrigin: Item.TopLeft
        readonly property point at: Guide.cardPosition(Qt.size(width * scale, height * scale), Qt.size(root.width, root.height), Guide.area)
        x: at.x
        y: at.y
        Behavior on x { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        Behavior on y { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        radius: 14 * AppTheme.cornerScale
        color: AppTheme.overlayStrong
        border.width: 1
        border.color: AppTheme.overlayBorder
        // reading it keeps the Help panel as it is
        property bool helpHold: true
        // the card takes its own clicks
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }
        Rectangle {
            width: parent.width
            height: 4
            radius: 2
            color: AppTheme.accent
            Rectangle {
                width: parent.width * (Guide.step + 1) / Guide.stepCount
                height: parent.height
                radius: 2
                color: AppTheme.accentHover
            }
        }
        ColumnLayout {
            id: content
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 18
            anchors.topMargin: 20
            spacing: 10
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Guided first run · %1 of %2").arg(Guide.step + 1).arg(Guide.stepCount)
                    color: AppTheme.accent
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                Label {
                    objectName: "guideClose"
                    text: "×"
                    color: closeMouse.containsMouse ? AppTheme.text : AppTheme.textMuted
                    font.pixelSize: 18
                    MouseArea {
                        id: closeMouse
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Guide.close()
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                text: Guide.title
                color: AppTheme.text
                font.pixelSize: 18
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                visible: Guide.problem.length === 0 && !Guide.opening
                text: Guide.text
                textFormat: Text.MarkdownText
                color: AppTheme.text
                font.pixelSize: 13
                lineHeight: 1.25
                wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                visible: Guide.opening
                text: qsTr("Opening A12-Speed…")
                color: AppTheme.textMuted
            }
            Label {
                Layout.fillWidth: true
                visible: Guide.problem.length > 0
                text: Guide.problem
                color: AppTheme.error
                wrapMode: Text.WordWrap
            }
            // what the base run does now
            Label {
                Layout.fillWidth: true
                visible: Guide.outcome.length > 0
                text: Guide.outcome
                color: AppTheme.warning
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
            // what the step waits for
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                visible: Guide.waitingFor.length > 0 && Guide.problem.length === 0
                radius: 8 * AppTheme.cornerScale
                color: AppTheme.accentSoft
                Label {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    verticalAlignment: Text.AlignVCenter
                    text: "→  " + Guide.waitingFor
                    color: AppTheme.text
                    font.weight: Font.DemiBold
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 8
                ThemedButton {
                    objectName: "guideBack"
                    visible: Guide.step > 0 && Guide.problem.length === 0
                    text: qsTr("Back")
                    onClicked: Guide.back()
                }
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "guideManual"
                    visible: Guide.last
                    text: qsTr("Open the manual")
                    onClicked: Manual.open("start")
                }
                ThemedButton {
                    objectName: "guideNext"
                    visible: Guide.problem.length === 0 && !Guide.opening
                    highlighted: Guide.waitingFor.length === 0
                    text: Guide.last ? qsTr("Finish") : Guide.waitingFor.length > 0 ? qsTr("Skip") : qsTr("Next")
                    onClicked: Guide.next()
                }
            }
        }
    }

    // the offer, on a first launch
    Rectangle {
        objectName: "guideOffer"
        visible: root.offering
        width: 360
        height: offer.implicitHeight + 36
        scale: AppTheme.zoom
        transformOrigin: Item.BottomRight
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 24 * scale
        radius: 14 * AppTheme.cornerScale
        color: AppTheme.overlayStrong
        border.width: 1
        border.color: AppTheme.overlayBorder
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }
        ColumnLayout {
            id: offer
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 18
            spacing: 10
            Label {
                Layout.fillWidth: true
                text: qsTr("New to ForeverTAS?")
                color: AppTheme.text
                font.pixelSize: 17
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("A guided first run on A12-Speed, from your game: a demo of two searches on its demo run, one on the finish, one on the start. About ten minutes.")
                color: AppTheme.text
                wrapMode: Text.WordWrap
                font.pixelSize: 13
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "guideOfferLater"
                    text: qsTr("Not now")
                    onClicked: Guide.markOffered()
                }
                ThemedButton {
                    objectName: "guideOfferStart"
                    text: qsTr("Start")
                    highlighted: true
                    onClicked: Guide.start()
                }
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Help > Guided first run brings it back.")
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
        }
    }
}
