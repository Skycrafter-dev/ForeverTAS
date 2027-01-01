import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import ForeverTAS.Viewer 1.0

// The manual (Manual, C++): the chapters on the left (the one open with its
// sections, the section being read lit) or what a search found; the chapter
// on the right, its diagrams drawn by ManualDiagram.
Window {
    id: root
    objectName: "manualWindow"
    title: qsTr("ForeverTAS manual")
    width: 1100
    height: 780
    minimumWidth: 640
    minimumHeight: 420
    color: AppTheme.window
    visible: Manual.shown
    onClosing: Manual.shown = false
    // Whether the keys go to this window. (active is also true while they go
    // to the main window, which this one belongs to.)
    readonly property bool holdsKeys: activeFocusItem !== null

    // the section at the top of the page
    readonly property string readingSection:
        Manual.sectionOf(pages.indexAt(pages.width / 2, pages.contentY + 60))

    Connections {
        target: Manual
        function onPlaceChanged() {
            if (Manual.targetBlock <= 0) pages.positionViewAtBeginning()
            else pages.positionViewAtIndex(Manual.targetBlock, ListView.Beginning)
            root.raise()
            root.requestActivate()
        }
    }
    Shortcut {
        objectName: "closeManualShortcut"
        // (a window that belongs to another also gets that one's keys: both
        // at once would leave Ctrl+W doing nothing there)
        enabled: root.holdsKeys
        sequences: [StandardKey.Close]
        onActivated: Manual.shown = false
    }
    Shortcut {
        // (every key the system finds with: Ctrl+F, and F3 on Windows)
        sequences: [StandardKey.Find]
        onActivated: search.forceActiveFocus()
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // ---- the sidebar
        Rectangle {
            Layout.preferredWidth: 290
            Layout.minimumWidth: 290
            Layout.maximumWidth: 290
            Layout.fillHeight: true
            color: Qt.rgba(1, 1, 1, 0.025)
            clip: true

            ColumnLayout {
                anchors.fill: parent
                anchors.topMargin: 18
                anchors.bottomMargin: 8
                spacing: 12

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: 20
                    Layout.rightMargin: 16
                    spacing: 2
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Manual")
                        color: AppTheme.text
                        font.pixelSize: 20
                        font.weight: Font.DemiBold
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("How ForeverTAS works, and how to TAS with it")
                        color: AppTheme.textMuted
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                ThemedTextField {
                    id: search
                    objectName: "manualSearch"
                    Layout.fillWidth: true
                    Layout.leftMargin: 16
                    Layout.rightMargin: 16
                    implicitHeight: 32
                    placeholderText: qsTr("Search the manual (Ctrl+F)")
                    placeholderTextColor: AppTheme.textMuted
                    color: AppTheme.text
                    font.pixelSize: 13
                    leftPadding: 10
                    selectByMouse: true
                    Keys.onEscapePressed: text = ""
                    Keys.onReturnPressed: if (results.count > 0) Manual.open(Manual.search(text)[0].place)
                    background: Rectangle {
                        radius: 6 * AppTheme.cornerScale
                        color: AppTheme.field
                        border.width: 1
                        border.color: search.activeFocus ? AppTheme.focus : AppTheme.fieldBorder
                    }
                }

                // the chapters
                ListView {
                    id: contents
                    objectName: "manualContents"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: search.text.length === 0
                    clip: true
                    spacing: 2
                    leftMargin: 10
                    rightMargin: 10
                    boundsBehavior: Flickable.StopAtBounds
                    model: Manual.chapters
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    delegate: Column {
                        id: chapterEntry
                        required property var modelData
                        readonly property bool open: Manual.chapter === modelData.id
                        width: ListView.view.width - 20
                        spacing: 1

                        Rectangle {
                            objectName: "manualChapter_" + chapterEntry.modelData.id
                            width: parent.width
                            height: 36
                            radius: 6 * AppTheme.cornerScale
                            color: chapterEntry.open ? AppTheme.selection
                                   : chapterMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.05) : "transparent"
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 10
                                spacing: 10
                                Rectangle {
                                    Layout.preferredWidth: 22
                                    Layout.preferredHeight: 22
                                    radius: 11
                                    color: chapterEntry.open ? AppTheme.accent : Qt.rgba(1, 1, 1, 0.07)
                                    Label {
                                        anchors.centerIn: parent
                                        text: chapterEntry.modelData.number
                                        color: chapterEntry.open ? AppTheme.textOnAccent : AppTheme.textMuted
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: chapterEntry.modelData.title
                                    color: AppTheme.text
                                    font.pixelSize: 13
                                    font.weight: chapterEntry.open ? Font.DemiBold : Font.Normal
                                    elide: Text.ElideRight
                                }
                            }
                            MouseArea {
                                id: chapterMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: Manual.open(chapterEntry.modelData.id)
                            }
                        }

                        Repeater {
                            model: chapterEntry.open ? chapterEntry.modelData.sections : []
                            delegate: Rectangle {
                                id: sectionRow
                                required property var modelData
                                readonly property bool reading: root.readingSection === modelData.anchor
                                objectName: "manualSection_" + modelData.anchor
                                width: chapterEntry.width
                                height: 30
                                radius: 5 * AppTheme.cornerScale
                                color: sectionRow.reading ? Qt.rgba(1, 1, 1, 0.05)
                                       : sectionMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.035) : "transparent"
                                Rectangle {
                                    x: 19
                                    width: 2
                                    height: parent.height
                                    color: sectionRow.reading ? AppTheme.accent : Qt.rgba(1, 1, 1, 0.08)
                                }
                                Label {
                                    anchors.fill: parent
                                    anchors.leftMargin: 32
                                    anchors.rightMargin: 8
                                    verticalAlignment: Text.AlignVCenter
                                    text: sectionRow.modelData.title
                                    color: sectionRow.reading || sectionMouse.containsMouse ? AppTheme.text : AppTheme.textMuted
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                                MouseArea {
                                    id: sectionMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: Manual.open(chapterEntry.modelData.id + "#" + sectionRow.modelData.anchor)
                                }
                            }
                        }
                    }
                }

                // what a search found
                ListView {
                    id: results
                    objectName: "manualResults"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: search.text.length > 0
                    clip: true
                    spacing: 4
                    leftMargin: 10
                    rightMargin: 10
                    boundsBehavior: Flickable.StopAtBounds
                    model: visible ? Manual.search(search.text) : []
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    delegate: Rectangle {
                        id: result
                        required property var modelData
                        width: ListView.view.width - 20
                        height: resultText.implicitHeight + 16
                        radius: 6 * AppTheme.cornerScale
                        color: resultMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(1, 1, 1, 0.02)
                        ColumnLayout {
                            id: resultText
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 2
                            Label {
                                Layout.fillWidth: true
                                text: result.modelData.title
                                color: AppTheme.text
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Label {
                                Layout.fillWidth: true
                                text: result.modelData.chapter
                                color: AppTheme.accent
                                font.pixelSize: 11
                            }
                            Label {
                                Layout.fillWidth: true
                                text: result.modelData.snippet
                                color: AppTheme.textMuted
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                maximumLineCount: 3
                                elide: Text.ElideRight
                            }
                        }
                        MouseArea {
                            id: resultMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: Manual.open(result.modelData.place)
                        }
                    }
                    Label {
                        anchors.centerIn: parent
                        visible: results.count === 0
                        text: qsTr("Nothing found")
                        color: AppTheme.textMuted
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: AppTheme.border
        }

        // ---- the chapter
        ListView {
            id: pages
            objectName: "manualPages"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            bottomMargin: 40
            boundsBehavior: Flickable.StopAtBounds
            model: Manual.blocks
            // the readable column, centred
            readonly property real column: Math.min(760, width - 96)
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            delegate: Loader {
                required property var modelData
                property var block: modelData
                width: ListView.view.width
                sourceComponent: modelData.kind === "title" ? titleBlock
                               : modelData.kind === "heading" ? headingBlock
                               : modelData.kind === "diagram" ? diagramBlock : textBlock
            }
            footer: Item {
                width: ListView.view.width
                height: 110
                RowLayout {
                    width: pages.column
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottom: parent.bottom
                    spacing: 12
                    Repeater {
                        model: [Manual.previousChapter, Manual.nextChapter]
                        delegate: Rectangle {
                            id: neighbour
                            required property var modelData
                            required property int index
                            readonly property bool next: index === 1
                            Layout.fillWidth: true
                            Layout.preferredHeight: 62
                            visible: modelData.id !== undefined
                            radius: 8 * AppTheme.cornerScale
                            color: neighbourMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.06) : Qt.rgba(1, 1, 1, 0.03)
                            border.width: 1
                            border.color: AppTheme.border
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: neighbour.next ? Text.AlignRight : Text.AlignLeft
                                    text: neighbour.next ? qsTr("Next") : qsTr("Previous")
                                    color: AppTheme.textMuted
                                    font.pixelSize: 11
                                }
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: neighbour.next ? Text.AlignRight : Text.AlignLeft
                                    text: neighbour.next ? (neighbour.modelData.title ?? "") + "  →" : "←  " + (neighbour.modelData.title ?? "")
                                    color: AppTheme.text
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                            }
                            MouseArea {
                                id: neighbourMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: Manual.open(neighbour.modelData.id)
                            }
                        }
                    }
                }
            }
        }
    }

    // A play/pause/step button: its glyph drawn, not a font's.
    component TransportButton: Rectangle {
        id: button
        property string glyph: "play"
        property bool primary: false
        signal clicked()
        implicitWidth: primary ? 40 : 32
        implicitHeight: 32
        radius: height / 2
        color: primary ? (buttonMouse.containsMouse ? AppTheme.accentHover : AppTheme.accent)
               : buttonMouse.containsMouse ? AppTheme.controlHover : AppTheme.control
        Shape {
            anchors.centerIn: parent
            width: 16
            height: 16
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeWidth: 0
                strokeColor: "transparent"
                fillColor: button.primary ? AppTheme.textOnAccent : AppTheme.text
                PathSvg {
                    path: button.glyph === "play" ? "M5 2 L14 8 L5 14 Z"
                        : button.glyph === "pause" ? "M3.5 2.5 H6.5 V13.5 H3.5 Z M9.5 2.5 H12.5 V13.5 H9.5 Z"
                        : button.glyph === "next" ? "M3 3 L10 8 L3 13 Z M11 3 H13 V13 H11 Z"
                        : button.glyph === "back" ? "M13 3 L6 8 L13 13 Z M3 3 H5 V13 H3 Z"
                        : "M2 3 H4 V13 H2 Z M9 3 L4.5 8 L9 13 Z M14.5 3 L10 8 L14.5 13 Z"
                }
            }
        }
        MouseArea {
            id: buttonMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: button.clicked()
        }
    }

    Component {
        id: titleBlock
        Item {
            implicitHeight: titleColumn.implicitHeight + 46
            ColumnLayout {
                id: titleColumn
                width: pages.column
                y: 36
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 4
                Label {
                    text: qsTr("Chapter %1 of %2").arg(Manual.chapterNumber).arg(Manual.chapterCount)
                    color: AppTheme.accent
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.letterSpacing: 0.6
                }
                Label {
                    Layout.fillWidth: true
                    text: parent.parent.parent ? parent.parent.parent.block.text : ""
                    color: AppTheme.text
                    font.pixelSize: 30
                    font.weight: Font.DemiBold
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    Component {
        id: headingBlock
        Item {
            implicitHeight: heading.implicitHeight + 34
            Label {
                id: heading
                width: pages.column
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 8
                text: parent.parent ? parent.parent.block.text : ""
                color: AppTheme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
        }
    }

    Component {
        id: textBlock
        Item {
            implicitHeight: body.implicitHeight + 10
            Label {
                id: body
                width: pages.column
                anchors.horizontalCenter: parent.horizontalCenter
                text: parent.parent ? parent.parent.block.text : ""
                textFormat: Text.MarkdownText
                wrapMode: Text.WordWrap
                color: AppTheme.text
                linkColor: AppTheme.accent
                font.pixelSize: 14
                lineHeight: 1.3
                // a link to another place in the manual ("chapter#section")
                onLinkActivated: link => Manual.open(link)
                HoverHandler {
                    cursorShape: body.hoveredLink.length > 0 ? Qt.PointingHandCursor : Qt.ArrowCursor
                }
            }
        }
    }

    Component {
        id: diagramBlock
        Item {
            implicitHeight: card.height + 22
            Rectangle {
                id: card
                width: pages.column
                height: cardColumn.implicitHeight + 28
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.verticalCenter: parent.verticalCenter
                radius: 10 * AppTheme.cornerScale
                color: Qt.rgba(1, 1, 1, 0.03)
                border.width: 1
                border.color: AppTheme.border
                ColumnLayout {
                    id: cardColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 14
                    spacing: 10
                    Label {
                        Layout.fillWidth: true
                        text: diagram.caption
                        wrapMode: Text.WordWrap
                        color: AppTheme.textMuted
                        font.pixelSize: 12
                    }
                    ManualDiagram {
                        id: diagram
                        objectName: "manualDiagram_" + kind
                        Layout.fillWidth: true
                        Layout.preferredHeight: width * aspect
                        kind: card.parent && card.parent.parent ? card.parent.parent.block.diagram : ""
                        textColor: AppTheme.text
                        mutedColor: AppTheme.textMuted
                        accentColor: AppTheme.accent
                        warnColor: AppTheme.warning
                        infoColor: AppTheme.info
                        surfaceColor: "#18201c"
                    }
                    // what the step shows, in words
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.max(44, narration.implicitHeight + 20)
                        visible: diagram.animated
                        radius: 8 * AppTheme.cornerScale
                        color: AppTheme.accentSoft
                        Rectangle {
                            width: 3
                            height: parent.height - 12
                            anchors.verticalCenter: parent.verticalCenter
                            x: 8
                            radius: 1.5
                            color: AppTheme.accent
                        }
                        Label {
                            id: narration
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 20
                            anchors.rightMargin: 12
                            text: diagram.narration
                            wrapMode: Text.WordWrap
                            color: AppTheme.text
                            font.pixelSize: 13
                        }
                    }
                    // play, pause, step, slower
                    RowLayout {
                        Layout.fillWidth: true
                        visible: diagram.animated
                        spacing: 6
                        TransportButton { glyph: "restart"; onClicked: diagram.restart() }
                        TransportButton { glyph: "back"; onClicked: diagram.previous() }
                        TransportButton {
                            glyph: diagram.playing ? "pause" : "play"
                            primary: true
                            onClicked: diagram.playing = !diagram.playing
                        }
                        TransportButton { glyph: "next"; onClicked: diagram.next() }
                        ThemedSlider {
                            Layout.fillWidth: true
                            from: 0
                            to: 1
                            value: diagram.progress
                            onMoved: diagram.progress = value
                            onPressedChanged: if (pressed) diagram.playing = false
                        }
                        Label {
                            text: diagram.stepLabel
                            color: AppTheme.textMuted
                            font.pixelSize: 12
                        }
                        Row {
                            spacing: 2
                            Repeater {
                                model: [0.25, 0.5, 1]
                                delegate: Rectangle {
                                    id: speedChip
                                    required property real modelData
                                    width: 38
                                    height: 26
                                    radius: 6 * AppTheme.cornerScale
                                    color: diagram.speed === modelData ? AppTheme.accent
                                           : speedMouse.containsMouse ? AppTheme.controlHover : AppTheme.control
                                    Label {
                                        anchors.centerIn: parent
                                        text: speedChip.modelData === 0.25 ? "¼×" : speedChip.modelData === 0.5 ? "½×" : "1×"
                                        color: diagram.speed === speedChip.modelData ? AppTheme.textOnAccent : AppTheme.text
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    MouseArea {
                                        id: speedMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: diagram.speed = speedChip.modelData
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
