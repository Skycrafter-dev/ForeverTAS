import QtQuick
import ForeverTAS.Viewer 1.0

// One panel's content. DockSpace decides which frame (glass sheet) shows it
// and lays it out in that frame's body; the panel itself only says what it
// is called, whether it has anything to show, and how small it may get.
Item {
    id: panel

    readonly property bool isDockPanel: true
    property string panelId
    property string title
    // False hides the panel and gives its space back (for example the
    // checkpoint splits before a run has any).
    property bool available: true
    // How small the content may get; none by default: a panel can shrink to
    // its header, and what does not fit is cut off.
    property real minimumContentWidth: 0
    property real minimumContentHeight: 0
    property real padding: 0
    // Called instead of closing, for panels whose visibility something
    // else owns (the whiteboard's drawing list).
    property var closeHandler: null

    // Set by DockSpace.
    property Item frame: null
    // In a stacked group: where its section lies, and whether it is open.
    readonly property var section: frame !== null && frame.style === "stacked" ? frame.sections[panelId] : undefined
    readonly property bool stacked: section !== undefined
    readonly property bool onTop: frame !== null && !frame.collapsed
                                  && (stacked ? section.expanded === true : frame.currentPanel === panelId)
    // Compact (its header's button): a denser design at the same text size,
    // handed down to everything in it (Density.compact): shorter controls,
    // less space, section titles and explanations left to the Help panel.
    readonly property bool compact: Preferences.compactPanels.indexOf(panelId) >= 0
    readonly property real contentScale: 1
    Density.compact: compact

    visible: onTop && frame.opacity > 0.01
    opacity: frame ? frame.opacity : 0
    x: frame ? frame.x + frame.sideWidth + padding : 0
    y: frame ? frame.y + frame.headerSpace + (stacked ? 4 + section.contentY : 0) + padding : 0
    scale: contentScale
    transformOrigin: Item.TopLeft
    width: frame ? Math.max(0, frame.width - frame.sideWidth - 2 * padding) / contentScale : 0
    height: frame ? Math.max(0, (stacked ? section.contentHeight : frame.height - frame.headerSpace) - 2 * padding)
                    / contentScale : 0
    z: frame ? frame.z + 0.5 : 0
    clip: true
}
