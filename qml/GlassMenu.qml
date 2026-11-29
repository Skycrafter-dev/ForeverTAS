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

    topPadding: 6
    bottomPadding: 6
    leftPadding: 6
    rightPadding: 6
    implicitWidth: Math.min(520, Math.max(240, widestItem + leftPadding + rightPadding))
    delegate: ThemedMenuItem {}

    background: GlassPopupBackground {
        implicitWidth: 240
        radius: 12 * AppTheme.cornerScale
    }
}
