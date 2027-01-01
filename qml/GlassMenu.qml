import QtQuick
import QtQuick.Controls

// A drop-down menu on glass, as wide as its widest item (up to a limit).
Menu {
    id: menu

    // the widest item's own width
    readonly property real widestItem: {
        let widest = 0
        for (let index = 0; index < count; ++index) {
            const item = itemAt(index)
            if (item && item.visible)
                widest = Math.max(widest, item.implicitWidth)
        }
        return widest
    }
    // All rows together. The list's contentHeight is only an estimate from
    // the rows in view, which would make the menu's height depend on itself.
    readonly property real rowsHeight: {
        let total = 0
        for (let index = 0; index < count; ++index)
            total += itemAt(index)?.height ?? 0
        return total
    }

    topPadding: 6
    bottomPadding: 6
    leftPadding: 6
    rightPadding: 6
    implicitWidth: Math.min(520, Math.max(240, widestItem + leftPadding + rightPadding))
    // Keep the viewport, not just the painted popup, inside the window.
    // Otherwise an oversized menu can be cropped without becoming scrollable.
    // The overlay's height, not the window's: zoomed, a menu is measured in
    // the overlay's larger or smaller pixels.
    readonly property Item hostOverlay: menu.parent ? menu.parent.Overlay.overlay : null
    topMargin: 6
    bottomMargin: 6
    height: hostOverlay ? Math.min(implicitHeight, Math.max(0, hostOverlay.height - topMargin - bottomMargin))
                        : implicitHeight
    delegate: ThemedMenuItem {}
    // Qt's own list, without moving its (invisible) highlight to each item
    // hovered: that took up to two seconds at every hover, the whole window
    // drawn again all along, and the highlight answered the mouse late on
    // slower graphics cards.
    contentItem: ListView {
        id: menuList
        implicitHeight: menu.rowsHeight
        model: menu.contentModel
        interactive: contentHeight > height + 0.5
        clip: true
        currentIndex: menu.currentIndex
        // Menu owns keyboard navigation. Keep its active row on screen even
        // when there is no visible ListView highlight item.
        keyNavigationEnabled: false
        onCurrentIndexChanged: {
            if (menu.visible && interactive && currentIndex >= 0)
                positionViewAtIndex(currentIndex, ListView.Contain)
        }
        boundsBehavior: Flickable.StopAtBounds
        WheelHandler {
            target: null
            onWheel: event => {
                if (!menuList.interactive)
                    return
                const delta = event.pixelDelta.y || event.angleDelta.y / 120 * 40
                if (delta === 0)
                    return
                menuList.contentY = Math.max(menuList.originY, Math.min(
                    menuList.originY + menuList.contentHeight - menuList.height,
                    menuList.contentY - delta))
                event.accepted = true
            }
        }
        highlightMoveDuration: 0
        highlightResizeDuration: 0
        ScrollIndicator.vertical: ScrollIndicator {}
    }

    background: GlassPopupBackground {
        implicitWidth: 240
        radius: 12 * AppTheme.cornerScale
    }
}
